"""Differential evidence for native input-budget arithmetic, no provider I/O."""
from __future__ import annotations

from dataclasses import replace
import json
import math
import os
from pathlib import Path
import random
import struct
import subprocess

import pytest

from pal.llm.ir import (
    GenerationPolicyIR, ImagePartIR, InstructionScopeIR, LLMMessageIR,
    LLMRequestIR, MessageRole, ReasoningPartIR, ReplayEnvelope, TextPartIR,
    WireShape,
)
from pal.llm.runtime import _estimate_request_tokens
from pal.llm.serde import request_to_payload
from pal.shared.tool_protocol import ToolCallIR, ToolDefinitionIR, ToolResultIR
from tests.test_native_live_bridge import native_module  # noqa: F401


@pytest.fixture
def driver():
    explicit = os.environ.get("PAL_NATIVE_BUDGET_DRIVER")
    root = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    path = Path(explicit) if explicit else Path(root) / "native_budget_noexcept_driver" if root else None
    if path is None or not path.is_file():
        pytest.skip("native budget driver not built")
    return path


def run(driver, mode, values):
    process = subprocess.run(
        [str(driver), mode], input=json.dumps(values, ensure_ascii=False, allow_nan=False),
        capture_output=True, text=True, timeout=15,
    )
    assert process.returncode == 0, process.stderr
    return json.loads(process.stdout)


def test_python_json_byte_count_without_rendering(driver):
    values = [
        0.0, -0.0, 1.0, 1e15, 1e16, 1e-4, 1e-5, 1e-7,
        5e-324, 1.7976931348623157e308, 2**64 - 1, -(2**63),
        "中文🐔\0\x1f\r\n\\\"", "éü", {"日本語": [True, None, 1, 1.0, 1e-7, {"z": "hi", "a": "\t"}]},
    ]
    rng = random.Random(20261201)
    while len(values) < 20_000:
        value = struct.unpack("d", rng.randbytes(8))[0]
        if math.isfinite(value):
            values.append(value)
    assert run(driver, "json", values) == [len(json.dumps(v, ensure_ascii=False).encode()) for v in values]


def test_request_budget_matches_python(driver):
    scoped = LLMMessageIR(MessageRole.DEVELOPER, (TextPartIR("once"),), message_id="scope",
                         instruction_scope=InstructionScopeIR.NEXT_USER_MESSAGE)
    user = LLMMessageIR(MessageRole.USER, (TextPartIR("界面🐔"), ImagePartIR("https://example.invalid/a.png")), message_id="user")
    call = LLMMessageIR(MessageRole.ASSISTANT,
        (ReasoningPartIR("分析"), ToolCallIR("call", "工具", {"x": [1e-7, 1.0, "你好\n"]})), message_id="call")
    result = LLMMessageIR(MessageRole.TOOL, (ToolResultIR("call", "工具", "结果", True),), message_id="result")
    replay = LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("not counted"),), message_id="replay",
        replay=ReplayEnvelope(WireShape.OPENAI_RESPONSE, "endpoint", "model", {"output": [{"id": "中文", "x": 1e16}]},
                              {"discarded": "x" * 100}))
    window = LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("opaque"),), message_id="window",
        replay=ReplayEnvelope(WireShape.OPENAI_RESPONSE, "endpoint", "model",
                              {"_pal_compaction": {"input_token_upper_bound": 1234}, "output": [{"encrypted_content": "opaque"}]}))
    tool = ToolDefinitionIR("工具", "描述🐔", {"type": "object", "default": {"x": 1e-7}})
    seq = (scoped, user, call, result, replay, window)
    requests = []
    for start in range(len(seq) + 1):
        for end in range(start, len(seq) + 1):
            request = LLMRequestIR(seq[start:end], (tool,), GenerationPolicyIR(100),
                                   request_instructions="额外说明\n")
            requests.append(request)
            requests.append(replace(request, tools=(), request_instructions=""))
    assert run(driver, "request", [request_to_payload(r) for r in requests]) == [
        _estimate_request_tokens(r) for r in requests
    ]


@pytest.mark.parametrize("retained", [False, True])
def test_portal_native_usage_boundary_exact_semantics(native_module, retained, monkeypatch):
    from pal.llm.context_budget import UsageBoundary, message_fingerprint
    from pal.llm.ir import PromptRegionIR
    from pal.llm.native_model_service import NativeModelHost

    if not getattr(native_module, "MODEL_SERVICE_ENABLED", False):
        pytest.skip("model-enabled native extension required")
    system = LLMMessageIR(MessageRole.SYSTEM, (TextPartIR("固定"),), message_id="system",
                          prompt_region=PromptRegionIR.STABLE_SYSTEM)
    old = LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("local"),), message_id="old",
        replay=ReplayEnvelope(WireShape.OPENAI_RESPONSE, "endpoint", "model", {"a": 1, "b": 2}),
        prompt_region=PromptRegionIR.SETTLED_HISTORY)
    user = LLMMessageIR(MessageRole.USER, (TextPartIR("hello"),), message_id="user")
    response = LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("hi"),), message_id="response")
    tail = LLMMessageIR(MessageRole.USER, (TextPartIR("next🐔"),), message_id="next")
    tools = (ToolDefinitionIR("read", "描述", {"x": 1, "y": True}),)
    base = LLMRequestIR((system, old, user), tools, GenerationPolicyIR(100), request_instructions="once")
    boundary = UsageBoundary(tuple(message_fingerprint(m) for m in (*base.messages, response)),
                             base.tools, base.policy.reasoning_context, 142, base.request_instructions)
    successor = replace(base, messages=(*base.messages, response, tail))
    cases = [
        successor,
        replace(successor, messages=(replace(system, message_id="renamed", metadata={"local": 1}), old, user, response, tail)),
        replace(successor, messages=(replace(system, parts=(TextPartIR("其他"),)), old, user, response, tail)),
        replace(successor, messages=(system, replace(old, replay=replace(old.replay, payload={"b": 2, "a": 1})), user, response, tail)),
        replace(successor, messages=(system, replace(old, prompt_region=PromptRegionIR.ACTIVE_DYNAMIC), user, response, tail)),
        replace(successor, messages=(system, replace(old, parts=(TextPartIR("ignored by replay"),)), user, response, tail)),
        replace(successor, messages=(*base.messages, response)),
        replace(successor, request_instructions="another"),
        replace(successor, tools=(ToolDefinitionIR("read", "描述", {"y": 1, "x": 1.0}),)),
        replace(successor, tools=(ToolDefinitionIR("read", "different", {"x": 1, "y": True}),)),
        replace(successor, policy=replace(successor.policy, reasoning_context="current_turn")),
    ]
    host = NativeModelHost(native_module)
    try:
        if retained:
            from pal.llm.native_model_service import NativeBudgetError, NativeBudgetLimits
            if not host.retains_usage_prefix:
                pytest.skip("measured usage prefix required")
            limits = NativeBudgetLimits(4096, 0, 128, 0, 0, 0, True, False, False)

            def measure(source, *, retain=True):
                return host.measure_budget("endpoint", "scope", "boundary", source, limits=limits, retain_usage=retain)

            assert measure(base, retain=False).usage_prefix is None
            prefix = measure(base).usage_prefix
            assert prefix.source() is base
            newer = replace(base, messages=(tail,))
            later = measure(newer).usage_prefix
            with monkeypatch.context() as patch:
                def forbid_request(*_):
                    pytest.fail("usage settlement re-encoded its measured request")

                patch.setattr(host, "_budget_value", forbid_request)
                host.remember_budget("endpoint", "scope", "boundary", newer, response, 999, usage_prefix=later)
                with pytest.raises(NativeBudgetError):
                    host.remember_budget("endpoint", "scope", "boundary", newer, response, 1, usage_prefix=prefix)
                host.remember_budget("endpoint", "scope", "boundary", base, response, 142, usage_prefix=prefix)
                with pytest.raises(NativeBudgetError):
                    host.remember_budget("endpoint", "other", "boundary", base, response, 1, usage_prefix=prefix)
                with pytest.raises(NativeBudgetError):
                    host.remember_budget("endpoint", "scope", "x" * 4097, base, response, 1, usage_prefix=prefix)
                # Settings can change the boundary key while a generation is in flight.
                host.remember_budget("endpoint", "scope", "refreshed", base, response, 55, usage_prefix=prefix)
            assert host.measure_budget("endpoint", "scope", "refreshed", successor).baseline == 55
        else:
            host.remember_budget("endpoint", "scope", "boundary", base, response, 142)
        for request in cases:
            measured = host.measure_budget("endpoint", "scope", "boundary", request)
            rest = boundary.tail(request)
            delta = replace(request, messages=rest, tools=(),
                request_instructions="" if request.request_instructions == boundary.request_instructions
                else request.request_instructions) if rest is not None else request
            growth = _estimate_request_tokens(delta) if delta.messages or delta.tools or delta.request_instructions else 0
            baseline = boundary.tokens if rest is not None else 0
            assert (measured.estimate, measured.growth, measured.baseline, measured.matched) == (
                growth + baseline, growth, baseline, rest is not None
            )
        assert not host.measure_budget("endpoint", "different", "boundary", successor).matched
        host.retain_endpoints(())
        assert not host.measure_budget("endpoint", "scope", "boundary", successor).matched
    finally:
        host.close()


@pytest.mark.parametrize("retained", [False, True])
def test_typed_usage_boundary_partitions_by_native_policy(native_module, retained, monkeypatch):
    from pal.llm.native_model_service import BudgetCode, NativeBudgetError, NativeBudgetLimits, NativeModelHost

    if not getattr(native_module, "MODEL_BOUNDARY_PROFILE_ENABLED", False):
        pytest.skip("native typed boundary profile required")
    host = NativeModelHost(native_module)
    user = LLMMessageIR(MessageRole.USER, (TextPartIR("user"),), message_id="u")
    reply = LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("reply"),), message_id="a")
    tail = LLMMessageIR(MessageRole.USER, (TextPartIR("next"),), message_id="r")
    base = LLMRequestIR((user,), (), GenerationPolicyIR(128, thinking_level="high", thinking_budget_tokens=64))
    successor = replace(base, messages=(user, reply, tail))
    old = (1, "a" * 64)
    live = (2, "a" * 64)
    try:
        if retained:
            limits = NativeBudgetLimits(4096, 0, 128, 0, 0, 0, False, False, False)
            receipt = host.measure_budget("endpoint", "scope", old, base, limits=limits, retain_usage=True)
            assert receipt.usage_prefix is not None
            with monkeypatch.context() as guard:
                guard.setattr(host, "_budget_value", lambda *_a, **_k: pytest.fail("usage boundary re-encoded measured request"))
                host.remember_budget("endpoint", "scope", live, base, reply, 142, usage_prefix=receipt.usage_prefix)
        else:
            host.remember_budget("endpoint", "scope", live, base, reply, 142)

        def measure(value=successor, profile=live, scope="scope"):
            return host.measure_budget("endpoint", scope, profile, value)
        assert measure().baseline == 142
        for profile in (old, (2, "b" * 64), "legacy"):
            assert not measure(profile=profile).matched
        for policy in (replace(base.policy, tool_choice="none"), replace(base.policy, thinking_level="low"),
                       replace(base.policy, thinking_budget_tokens=65), replace(base.policy, thinking_budget_tokens=None)):
            assert not measure(replace(successor, policy=policy)).matched
        # Temperature and max output are deliberately not in the legacy
        # cache partition; changing them must not invalidate usage reuse.
        assert measure(replace(successor, policy=replace(base.policy, temperature=0.25, max_output_tokens=256))).baseline == 142
        assert not measure(scope="other").matched
        for invalid in ((0, "a" * 64), (1, "invalid"), (1, "A" * 64)):
            with pytest.raises(NativeBudgetError) as error:
                measure(profile=invalid)
            assert error.value.code is BudgetCode.SCHEMA
        with pytest.raises(NativeBudgetError):
            measure(scope="")
        with pytest.raises(TypeError):
            measure(profile=(True, "a" * 64))
        assert measure().baseline == 142
    finally:
        host.close()


def test_native_boundary_configuration_cache_requires_exact_snapshot_and_live_bindings(native_module, monkeypatch):
    from pal.llm.endpoint_spec import LLMEndpointSpec
    from pal.llm.native_model_service import NativeModelHost
    from pal.llm.runtime import EndpointResolver, LLMRuntime
    from tests.test_llm_runtime_ir import _Invoker, _Settings
    from tests.test_model_switch import endpoint

    if not getattr(native_module, "MODEL_BOUNDARY_PROFILE_ENABLED", False):
        pytest.skip("native typed boundary profile required")
    raw = endpoint("endpoint", "gpt-6.2-sol", capabilities_blob={"custom_identity": {"n": 1, "zero": -0.0}})
    rt = LLMRuntime(EndpointResolver(endpoints=(raw,)), _Settings(), endpoint_invoker=_Invoker())
    host = NativeModelHost(native_module)
    req = LLMRequestIR((), (), GenerationPolicyIR(128), logical_scope_id="scope")
    digest = rt._endpoint_config_digest
    calls = []
    def counted(*args, **kwargs):
        calls.append(1)
        return digest(*args, **kwargs)
    monkeypatch.setattr(rt, "_endpoint_config_digest", counted)
    try:
        spec = LLMEndpointSpec.from_value(raw)
        scope, profile = rt._native_budget_key(spec, req, host)
        assert scope == "scope" and profile == (rt.cache_profile_generation, digest(spec))
        equivalent = LLMEndpointSpec.from_value(raw)
        assert equivalent is not spec
        assert rt._native_budget_key(equivalent, req, host) == (scope, profile)
        assert len(calls) == 1
        # JSON spelling is stricter than Python's numeric equality.
        raw.capabilities_blob = {"custom_identity": {"n": 1.0, "zero": -0.0}}
        changed = LLMEndpointSpec.from_value(raw)
        assert changed == spec
        assert rt._native_budget_key(changed, req, host)[1] != profile
        raw.capabilities_blob = {"custom_identity": {"n": 1.0, "zero": 0.0}}
        signed = LLMEndpointSpec.from_value(raw)
        assert signed == changed
        assert rt._native_budget_key(signed, req, host)[1] != (rt.cache_profile_generation, digest(changed))
        assert len(calls) == 3
        # A currently registered compatible endpoint changes the admitted
        # static route even if the target's immutable snapshot is identical.
        other = endpoint("other", raw.model_id, capabilities_blob=raw.capabilities_blob)
        rt.endpoint_resolver.endpoints = (raw, other)
        assert rt._native_budget_key(signed, req, host)[1] == (rt.cache_profile_generation, digest(signed))
        assert len(calls) == 4
        adapter = rt.model_adapters[raw.endpoint_id]
        rt.model_adapters[raw.endpoint_id] = replace(adapter, response_revision="new")
        assert rt._native_budget_key(signed, req, host)[1] == (rt.cache_profile_generation, digest(signed))
        assert len(calls) == 5
        # Mutable rows are recomputed, not trusted as reusable provenance.
        raw.context_window += 1
        assert rt._native_budget_key(raw, req, host)[1] == (rt.cache_profile_generation, digest(raw))
        assert len(calls) == 6
        rt.cache_profile_generation += 1
        assert rt._native_budget_key(signed, req, host)[1] == (rt.cache_profile_generation, digest(signed))
        assert len(calls) == 6
        assert rt._native_budget_key(signed, replace(req, logical_scope_id=""), host) == ("", "")
        host.retains_boundary_profile = False
        assert json.loads(rt._native_budget_key(signed, req, host)[1]) == [
            "scope", rt.cache_profile_generation, digest(signed), "auto", None, None]
    finally:
        host.close()
        rt.close()


@pytest.mark.parametrize("shape", list(WireShape))
def test_native_replay_guard_matches_structural_python_validation(native_module, shape):
    from pal.llm.native_model_service import BudgetCode, NativeBudgetError, NativeModelHost
    from pal.llm.replay_acceptance import has_opaque_continuation, validate_native_for_send
    from pal.llm.response_hook_contracts import ProviderResponseHookError

    if not getattr(native_module, "MODEL_SERVICE_ENABLED", False):
        pytest.skip("model-enabled native extension required")
    shape_data = {
        WireShape.OPENAI_COMPLETION: {"message": {"role": "assistant", "reasoning_content": "thought",
            "tool_calls": [{"id": "call", "function": {"name": "read", "arguments": '{"n":1,"x":true}'}}]}},
        WireShape.OPENAI_RESPONSE: {"output": [{"type": "reasoning", "encrypted_content": "opaque"},
            {"type": "function_call", "call_id": "call", "name": "read", "arguments": '{"n":1,"x":true}'}]},
        WireShape.ANTHROPIC_MESSAGES: {"content": [{"type": "thinking", "thinking": "thought", "signature": "signed"},
            {"type": "tool_use", "id": "call", "name": "read", "input": {"n": 1, "x": True}}]},
        WireShape.GEMINI_INTERACTIONS: {"steps": [{"type": "thought", "signature": "signed"},
            {"type": "function_call", "id": "call", "name": "read", "arguments": {"n": 1, "x": True}}]},
    }
    original = LLMMessageIR(MessageRole.ASSISTANT, (ReasoningPartIR("thought"),
        ToolCallIR("call", "read", {"x": 1, "n": 1.0})), message_id="a",
        replay=ReplayEnvelope(shape, "endpoint", "model", shape_data[shape]))
    invalid = replace(original, parts=(ReasoningPartIR("thought"), ToolCallIR("call", "read", {"x": 0, "n": 1})))
    missing = replace(original, parts=(ReasoningPartIR("thought"),))
    malformed = replace(original, replay=replace(original.replay, payload={"reasoning": {}}))
    policy = {"wire_shape": shape.value, "endpoint_id": "endpoint", "model_id": "model", "route_origin": "origin",
              "bindings": [], "aliases": [], "thinking_levels": ["high"], "effort_updates": False,
              "check_route": True, "check_payload": True}
    host = NativeModelHost(native_module)
    try:
        for message in (original, invalid, missing, malformed):
            assert has_opaque_continuation(message)
            request = LLMRequestIR((message,), (), GenerationPolicyIR(100))
            try:
                validate_native_for_send(message)
            except (ProviderResponseHookError, KeyError, TypeError, AttributeError):
                with pytest.raises(NativeBudgetError) as rejected:
                    host.measure_budget("endpoint", "scope", "", request, replay_policy=policy)
                assert rejected.value.code is BudgetCode.REPLAY_PAYLOAD
            else:
                assert host.measure_budget("endpoint", "scope", "", request, replay_policy=policy).estimate > 0
        foreign = replace(original, replay=replace(original.replay, endpoint_id="old"))
        req = LLMRequestIR((foreign,), (), GenerationPolicyIR(100))
        with pytest.raises(NativeBudgetError) as rejected:
            host.measure_budget("endpoint", "scope", "", req, replay_policy=policy)
        assert rejected.value.code is BudgetCode.OPAQUE_BINDING
        assert host.measure_budget("endpoint", "scope", "", req,
            replay_policy={**policy, "bindings": [[shape.value, "old", "model"]]}).estimate > 0
    finally:
        host.close()


def test_native_replay_policy_pin_cache_and_modes(native_module, monkeypatch):
    from pal.llm.compaction import native_origin
    from pal.llm.endpoint_spec import LLMEndpointSpec
    from pal.llm.native_model_service import BudgetCode, NativeBudgetError, NativeModelHost, without_replay_payload
    from pal.llm.runtime import EndpointResolver, LLMRuntime
    from pal.llm.endpoint import ShapeEndpointInvoker
    from pal.llm.transport import DirectEndpointTransport
    from tests.test_model_switch import endpoint, Settings

    if not getattr(native_module, "MODEL_REPLAY_GUARD_PIN_ENABLED", False):
        pytest.skip("native replay policy pin required")
    ep = endpoint("endpoint", "gpt-6.2-sol", capabilities_blob={})
    ep.capabilities_blob = {"replay_endpoint_aliases": {"old": native_origin(ep)}}
    spec = LLMEndpointSpec.from_value(ep)
    host = NativeModelHost(native_module)
    portable = LLMRuntime(EndpointResolver(endpoints=(ep,)), Settings("endpoint"),
                          endpoint_invoker=ShapeEndpointInvoker(transport=DirectEndpointTransport(
                              credential_resolver=lambda _: pytest.fail("unexpected provider I/O"))))
    calls = []
    factory = host._prepare_replay_policy

    def compile_policy(value):
        calls.append(value)
        return factory(value)

    monkeypatch.setattr(host, "_prepare_replay_policy", compile_policy)
    try:
        bindings = [["openai_response", "old", ep.model_id]]
        guard = portable._native_replay_policy(spec, bindings, check_replay=True, host=host)
        payload_only = portable._native_replay_policy(LLMEndpointSpec.from_value(ep), bindings, check_replay=False, host=host)
        assert guard.pin is payload_only.pin and len(calls) == 1
        assert host._guard_value(without_replay_payload(guard)) == (guard.pin, True, False)
        valid = LLMMessageIR(MessageRole.ASSISTANT, (ReasoningPartIR("thought"),),
            replay=ReplayEnvelope(WireShape.OPENAI_RESPONSE, "old", ep.model_id,
                {"output": [{"type": "reasoning", "encrypted_content": "opaque"}]}))
        invalid = replace(valid, replay=replace(valid.replay, payload={"output": [{"type": "reasoning"}]}))

        def measure(message, policy, endpoint_id="endpoint"):
            return host.measure_budget(endpoint_id, "scope", "", LLMRequestIR((message,), (), GenerationPolicyIR(100)),
                replay_policy=policy)

        legacy = portable._native_replay_policy(spec, bindings, check_replay=True)
        assert measure(valid, guard) == measure(valid, legacy)
        with pytest.raises(NativeBudgetError) as rejected:
            measure(invalid, guard)
        assert rejected.value.code is BudgetCode.REPLAY_PAYLOAD
        assert measure(invalid, without_replay_payload(guard)).estimate > 0
        with pytest.raises(NativeBudgetError) as rejected:
            measure(invalid, payload_only)
        assert rejected.value.code is BudgetCode.REPLAY_PAYLOAD
        with pytest.raises(NativeBudgetError) as rejected:
            measure(valid, guard, "different")
        assert rejected.value.code is BudgetCode.INVALID

        # Registry changes replace the authority; an already issued pin is
        # immutable and cannot silently inherit a later endpoint's policy.
        revised = portable._native_replay_policy(spec, [], check_replay=True, host=host)
        assert revised.pin is not guard.pin and len(calls) == 2
        with pytest.raises(NativeBudgetError) as rejected:
            measure(valid, revised)
        assert rejected.value.code is BudgetCode.OPAQUE_BINDING
        assert measure(valid, guard).estimate > 0
        unchecked = portable._native_replay_policy(spec, [], check_replay=False, host=host)
        assert unchecked.pin is revised.pin and measure(valid, unchecked).estimate > 0
        ep.credential_ref = "CHANGED_TEST_KEY"
        changed = portable._native_replay_policy(LLMEndpointSpec.from_value(ep), [], check_replay=True, host=host)
        assert changed.pin is not revised.pin and len(calls) == 3
        assert calls[-1][3] != calls[0][3] and calls[-1][5] == ()
        host.clear_endpoint_plans()
        assert portable._native_replay_policy(LLMEndpointSpec.from_value(ep), [], check_replay=True, host=host).pin is not changed.pin
        assert len(calls) == 4
    finally:
        portable.close()
        host.close()


def test_native_runtime_replay_guard_cannot_be_erased_by_model_hook(native_module, monkeypatch):
    from pal.llm import effort_updates, replay_acceptance
    from pal.llm.compaction import native_origin
    from pal.llm.endpoint import ShapeEndpointInvoker
    from pal.llm.model_hooks import ModelHook
    from pal.llm.native_model_invocation import NativeProjectionBridge
    from pal.llm.native_model_service import NativeModelHost
    from pal.llm.response_hook_contracts import ProviderResponseHookError
    from pal.llm.runtime import EndpointResolver, LLMRequestPreparationError, LLMRuntime
    from pal.llm.transport import DirectEndpointTransport
    from tests.test_model_switch import endpoint, Settings

    if not getattr(native_module, "MODEL_SERVICE_ENABLED", False):
        pytest.skip("model-enabled native extension required")
    ep = endpoint("endpoint", "gpt-6.2-sol", transport="http", capabilities_blob={})
    host = NativeModelHost(native_module)
    invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=lambda _: "offline"),
        native_model_host=host, native_projection_bridge=NativeProjectionBridge(host, direct=True))
    runtime = LLMRuntime(EndpointResolver(endpoints=(ep,)), Settings("endpoint"), endpoint_invoker=invoker)
    valid = LLMMessageIR(MessageRole.ASSISTANT, (ReasoningPartIR("thought"),), message_id="a",
        replay=ReplayEnvelope(WireShape.OPENAI_RESPONSE, "endpoint", ep.model_id,
            {"output": [{"type": "reasoning", "encrypted_content": "opaque"}]}))
    foreign = replace(valid, replay=replace(valid.replay, endpoint_id="old"))
    malformed = replace(valid, replay=replace(valid.replay, payload={"output": [{"type": "reasoning"}]}))
    wrong_effort = LLMMessageIR(MessageRole.USER, (TextPartIR("next"),), message_id="effort",
        metadata={"pal_effort_update": {"endpoint_id": "endpoint", "model_id": ep.model_id,
            "wire_shape": "openai_response", "route_origin": "other", "effort": "high"}})
    foreign_window = replace(valid, parts=(), replay=replace(valid.replay, payload={
        "_pal_compaction": {"version": 1, "origin": "other"},
        "output": [{"type": "compaction", "encrypted_content": "opaque"}]}))
    def request(message):
        return LLMRequestIR((message,), (), GenerationPolicyIR(100), logical_scope_id="guard")
    def forbidden(*args, **kwargs):
        pytest.fail("native compiler scanned Python replay payload")
    monkeypatch.setattr(replay_acceptance, "has_opaque_continuation", forbidden)
    monkeypatch.setattr(replay_acceptance, "validate_native_for_send", forbidden)
    monkeypatch.setattr(effort_updates, "incompatible_effort_update", forbidden)
    try:
        assert runtime._compile_request(ep, request(valid), count_native=False).estimated_input_tokens > 0
        with pytest.raises(ProviderResponseHookError, match="cannot be replayed"):
            runtime._compile_request(ep, request(malformed), count_native=False)
        with pytest.raises(LLMRequestPreparationError, match="effort updates"):
            runtime._compile_request(ep, request(wrong_effort), count_native=False)
        with pytest.raises(LLMRequestPreparationError, match="another model or service"):
            runtime._compile_request(ep, request(foreign_window), count_native=False)
        adapter = runtime.model_adapters["endpoint"]
        hook = ModelHook(ep.model_id, adjust_messages=lambda messages: tuple(
            replace(m, replay=None, parts=(TextPartIR("redacted"),)) for m in messages))
        runtime.model_adapters["endpoint"] = replace(adapter, hook=hook)
        # A transformed effective projection is no longer allowed to
        # certify the original's route or retained effort authority.
        with pytest.raises(LLMRequestPreparationError, match="another model"):
            runtime._compile_request(ep, request(foreign), count_native=False)
        with pytest.raises(LLMRequestPreparationError, match="another model or service"):
            runtime._compile_request(ep, request(foreign_window), count_native=False)
        # Payload validation belongs to the effective request, not original
        # content explicitly replaced by a trusted model hook.
        assert runtime._compile_request(ep, request(malformed), count_native=False).estimated_input_tokens > 0
    finally:
        runtime.close()


@pytest.fixture
def policy_host(native_module):
    from contextlib import closing
    from pal.llm.native_model_service import NativeModelHost

    if not getattr(native_module, "MODEL_SERVICE_ENABLED", False):
        pytest.skip("model-enabled native extension required")
    with closing(NativeModelHost(native_module)) as host:
        yield host


@pytest.mark.parametrize("case", [
    "far", "edge", "outside_edge", "unverified", "count_failed", "cancelled",
    "premium_local", "premium_provider", "at_standard", "premium_failed",
    "no_counter", "no_limits", "provider_cap", "image_failure", "required_failure",
])
def test_budget_policy_matches_portable_runtime(policy_host, monkeypatch, case):
    from types import SimpleNamespace

    from pal.llm import runtime as runtime_module
    from tests.test_model_compaction_strategies import runtime

    host = policy_host
    # This differential test injects a raw provider-count effect (int or
    # exception), not the live FF count stream. Keep the pure plan/settle
    # oracle boundary explicit. Strict live count receipts are exercised
    # independently by test_native_initial_budget.py.
    monkeypatch.setattr(host, "owns_initial_count_settlement", False)
    rt, ep, _ = runtime()
    user = LLMMessageIR(MessageRole.USER, (TextPartIR("x" * 400),))
    window = case == "required_failure"
    if window:
        user = LLMMessageIR(MessageRole.ASSISTANT, replay=ReplayEnvelope(WireShape.OPENAI_RESPONSE, ep.endpoint_id,
            ep.model_id, {"_pal_compaction": {"version": 1, "origin": "local"}, "output": [{"type": "compaction", "encrypted_content": "x"}]}))
    elif case == "image_failure":
        user = replace(user, parts=(ImagePartIR("https://example.invalid/img"),))
    compact = case.startswith("premium") or case == "at_standard"
    req = LLMRequestIR((user,), (), GenerationPolicyIR(100), metadata={
        "purpose": "memory_compaction_engine", "compaction_policy": True} if compact else {})
    growth = _estimate_request_tokens(req)
    rt.safety_margin_tokens = 10
    edge = 4 * growth + rt.safety_margin_tokens
    price = growth - 1 if case == "premium_local" else 2 * growth if compact or case == "no_counter" else None
    capacity = 0 if case == "no_limits" else 50_000
    ep.context_window = (0 if case == "no_limits" else 50_000 if case in {"far", "required_failure", "image_failure", "provider_cap"}
                         else edge + (case == "outside_edge"))
    monkeypatch.setattr(runtime_module, "physical_window", lambda _: capacity)
    monkeypatch.setattr(runtime_module, "standard_input_limit", lambda _: price)
    monkeypatch.setattr(runtime_module, "provider_input_maximum", lambda _: 300 if case == "provider_cap" else None)
    rt.model_adapters[ep.endpoint_id] = SimpleNamespace(input_counter=case != "no_counter")
    failure = RuntimeError("provider count refused")
    calls = []
    def count(*_args, **_kwargs):
        calls.append(True)
        yield from ()
        if case in {"count_failed", "cancelled", "image_failure", "required_failure", "premium_failed"}:
            raise failure
        return price if case == "at_standard" else (price or growth) + 1
    monkeypatch.setattr(rt, "_count_native_program", count)
    def prepare():
        try:
            return rt._budget_request(ep, req, verify=case not in {"unverified", "premium_local"},
                                      control=SimpleNamespace(cancelled=case == "cancelled"))
        except RuntimeError as exc:
            assert exc is failure
            return exc
    monkeypatch.setattr(rt, "_native_budget_host", lambda *_: None)
    oracle = prepare()
    expected_calls = len(calls)
    calls.clear()
    monkeypatch.setattr(rt, "_native_budget_host", lambda *_: host)
    def forbid(*_):
        pytest.fail("native planning re-entered the portable budget policy")
    if host.plans_budget:
        monkeypatch.setattr(rt, "_physical_input_budget", forbid)
    result = prepare()
    assert len(calls) == expected_calls
    assert result == oracle
    if case in {"cancelled", "required_failure"}:
        assert result is failure
    elif compact:
        assert bool(result.budget_details.get("premium_compact")) == (case in {"premium_local", "premium_provider"})
    if case in {"edge", "outside_edge"}:
        assert len(calls) == (case == "edge")


def test_count_settlement_uses_its_exact_terms_and_preserves_large_bounds(policy_host):
    from pal.llm.native_model_service import BudgetCode, BudgetCountAction, NativeBudgetError, NativeBudgetLimits

    host = policy_host
    if not host.plans_budget:
        pytest.skip("budget planning requires the current model binding")
    maximum = 2**64 - 1
    user = LLMMessageIR(MessageRole.USER, (TextPartIR("old"),))
    response = LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR("done"),))
    initial = LLMRequestIR((user,), (), GenerationPolicyIR(100))
    tail = replace(initial, messages=(user, response))
    host.remember_budget("endpoint", "scope", "boundary", initial, response, maximum)
    limits = NativeBudgetLimits(10_000, 0, 100, 99, 300, 5_000, True, True, True)
    measured = host.measure_budget("endpoint", "scope", "boundary", tail, limits=limits)
    assert measured.matched and measured.estimate == maximum and measured.growth == 0
    assert measured.plan.action is BudgetCountAction.PROBE
    # An intervening measurement has its own counter result and limits.
    later = host.measure_budget("endpoint", "scope", "boundary", tail, limits=limits._replace(standard=500)).plan
    assert host.settle_budget(later, 301) == (301, 500, False)
    assert host.settle_budget(measured.plan, 301) == (301, 9_801, True)
    assert host.settle_budget(measured.plan, None) == (maximum + 99, 300, False)
    with pytest.raises(NativeBudgetError) as invalid:
        host.settle_budget(later, -1)
    assert invalid.value.code is BudgetCode.LIMIT
    required = replace(initial, messages=(LLMMessageIR(MessageRole.ASSISTANT, replay=ReplayEnvelope(
        WireShape.OPENAI_RESPONSE, "endpoint", "model", {"_pal_compaction": {"version": 1, "origin": "x"},
        "output": [{"type": "compaction", "encrypted_content": "opaque"}]})),))
    plan = host.measure_budget("endpoint", "other", "key", required, limits=limits).plan
    assert plan.action is BudgetCountAction.REQUIRED
    with pytest.raises(NativeBudgetError) as missing:
        host.settle_budget(plan, None)
    assert missing.value.code is BudgetCode.INVALID
    host.close()
    assert host.settle_budget(later, 600) == (600, 9_801, True)
