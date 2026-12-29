"""Real native Count/Compact shape operations, including exact frozen L/R."""
from __future__ import annotations

from dataclasses import replace
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from itertools import product
import os
from pathlib import Path
import subprocess
import threading

import pytest

from pal.llm.context_budget import count_payload
from pal.llm.ir import PromptRegionIR, WireShape
from pal.llm.serde import request_to_payload
from pal.llm.shapes import codec_for_shape
from pal.llm.shapes.base import ShapeContext
from pal.shared.tool_protocol import ToolDefinitionIR
from tests.isolated_demo.developer.test_native_model_service import request


@pytest.mark.parametrize("shape,mode", [
    (shape, mode) for shape in (WireShape.OPENAI_RESPONSE, WireShape.ANTHROPIC_MESSAGES, WireShape.GEMINI_INTERACTIONS)
    for mode in ("full", "split")
])
@pytest.mark.parametrize("compact_case,instruction", [
    ("success", ""), ("bad_output", ""), ("provider_error", ""),
    ("success", 'request-local "finish" 继续'),
])
def test_native_auxiliary_full_projection(shape, mode, compact_case, instruction):
    if shape != WireShape.OPENAI_RESPONSE and compact_case != "success":
        pytest.skip("compact is specific to Responses")
    root = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not root:
        pytest.skip("native model build not supplied")
    build = Path(root).resolve()
    driver = build / "native_model_auxiliary_driver"
    if not driver.is_file():
        pytest.skip("native auxiliary driver not built")
    seen = []
    output = [{"type": "message", "role": "user", "content": [{"type": "input_text", "text": "echo"}]},
              {"type": "compaction", "encrypted_content": "opaque-offline"}]
    usage = {"input_tokens": 10, "output_tokens": 2}

    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, *_):
            pass

        def do_POST(self):
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            seen.append((self.path, body))
            if self.path.endswith("/compact"):
                payload = {"output": output, "usage": usage}
                if compact_case == "bad_output":
                    payload = {"output": [{"type": "compaction", "encrypted_content": ""}]}
                elif compact_case == "provider_error":
                    payload = {"error": {"message": "offline refusal"}}
            else:
                field = "totalTokens" if shape == WireShape.GEMINI_INTERACTIONS else "input_tokens"
                payload = {field: 17 if len(seen) == 1 else 9}
            raw = json.dumps(payload).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(raw)))
            self.end_headers()
            self.wfile.write(raw)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    base = request()
    req = replace(base, messages=tuple(replace(m, prompt_region=PromptRegionIR.STABLE_SYSTEM)
                  if i < 2 else m for i, m in enumerate(base.messages)),
                  tools=(ToolDefinitionIR("read", "offline", {"type": "object"}),),
                  request_instructions=instruction)
    try:
        proc = subprocess.run(
            [str(driver), str(build / f"pal_model_{shape.value}.so"), shape.value,
             f"http://127.0.0.1:{server.server_port}/v1", mode,
             *(["offline", json.dumps({"count_input": True, "instructions": True,
                 **({"compact": True} if shape == WireShape.OPENAI_RESPONSE else {})})] if instruction else [])],
            input=json.dumps(request_to_payload(req), ensure_ascii=False), text=True,
            capture_output=True, timeout=15,
        )
        assert proc.returncode == 0, proc.stderr
        result = json.loads(proc.stdout)
        wire = codec_for_shape(shape).encode(req, ShapeContext(shape, "endpoint", "offline")).payload
        assert seen[0][1] == count_payload(shape, wire)
        assert result["count"] == 17
        if shape == WireShape.OPENAI_RESPONSE:
            compact_payload = {"model": "offline", "input": wire["input"], "tools": wire["tools"]}
            assert [item[1] for item in seen[1:]] == [compact_payload, compact_payload]
            assert seen[1][0].endswith("/responses/input_tokens")
            assert seen[2][0].endswith("/responses/compact")
            assert result["compact_count"] == 9
            if compact_case == "success":
                assert result["output"] == output and result["usage"] == usage
            else:
                assert result["failure"] == (6 if compact_case == "bad_output" else 5)
            assert result["submitted"] == len(seen) == 3
        else:
            assert result["submitted"] == len(seen) == 1
        expected_chunked = (3 if shape == WireShape.OPENAI_RESPONSE else 1) if mode == "split" and shape != WireShape.GEMINI_INTERACTIONS else 0
        assert result["chunked"] == expected_chunked
    finally:
        server.shutdown()
        server.server_close()
        thread.join(timeout=2)


from tests.test_native_live_bridge import native_module  # noqa: E402,F401


def test_native_request_policy_matches_portable_rules(native_module):
    from pal.llm.endpoint_spec import LLMEndpointSpec
    from pal.llm.ir import GenerationPolicyIR
    from pal.llm.runtime import EndpointResolver, LLMRequestPreparationError, LLMRuntime
    from tests.test_llm_runtime_ir import _Invoker, _Settings
    from tests.test_model_switch import endpoint

    retained = getattr(native_module, "compile_retained_request_policy", None)
    compiler = retained or getattr(native_module, "compile_request_policy", None)
    if compiler is None:
        pytest.skip("image predates request policy")
    raw = endpoint("endpoint", "offline", thinking_levels_blob=["high", "off", "low"], default_thinking_level="high")
    runtime = LLMRuntime(EndpointResolver(endpoints=(raw,)), _Settings(), endpoint_invoker=_Invoker())
    source = request()
    try:
        for shape, cap, selection, level, budget, context, snapshot, persist in product(
            ("openai_response", "anthropic_messages"), (None, 2048), ("configured", "lowest_supported"),
            (None, "off", "medium", "high"), (None, 1023, 1024, 2048, 2**64),
            (None, "all_turns"), (None, "low", "medium", "invented"), (False, True),
        ):
            caps = {"reasoning_context": "current_turn"} if shape == "openai_response" else {}
            spec = LLMEndpointSpec.from_value(replace(LLMEndpointSpec.from_value(raw), wire_shape=shape,
                     max_output_tokens=cap, capabilities_blob=caps))
            policy = GenerationPolicyIR(2**64, thinking_level=level, thinking_selection=selection,
                                         thinking_budget_tokens=budget, reasoning_context=context)
            req = replace(source, metadata={"think_levels": {"endpoint": snapshot}} if snapshot is not None else {})
            before = dict(runtime.settings_repository.values)
            try:
                expected = runtime._compile_generation_policy(spec, policy, req, check_replay=persist)
            except LLMRequestPreparationError as error:
                expected = str(error)
            settings = dict(runtime.settings_repository.values)
            runtime.settings_repository.values = before
            try:
                actual = runtime._compile_native_generation_policy(spec, policy, req, compiler, check_replay=persist)
            except LLMRequestPreparationError as error:
                actual = str(error)
            assert actual == expected
            assert runtime.settings_repository.values == settings
            if retained is not None and isinstance(actual, GenerationPolicyIR):
                assert actual.native_policy_pin is not None
                assert replace(actual).native_policy_pin is None
    finally:
        runtime.close()


def test_retained_request_policy_envelope_and_refusal(native_module):
    from pal.llm.endpoint_spec import LLMEndpointSpec
    from pal.llm.ir import GenerationPolicyIR
    from pal.llm.native_model_service import BudgetCode, NativeBudgetError, NativeModelHost
    from pal.llm.runtime import EndpointResolver, LLMRuntime
    from tests.test_llm_runtime_ir import _Invoker, _Settings
    from tests.test_model_switch import endpoint

    compiler = getattr(native_module, "compile_retained_request_policy", None)
    if compiler is None:
        pytest.skip("image predates retained request policy")
    raw = endpoint("endpoint", "offline", thinking_levels_blob=["high", "off"], default_thinking_level="high")
    spec = LLMEndpointSpec.from_value(raw)
    runtime = LLMRuntime(EndpointResolver(endpoints=(raw,)), _Settings(), endpoint_invoker=_Invoker())
    host = NativeModelHost(native_module)
    source = replace(request(), policy=GenerationPolicyIR(4096, temperature=0.5, thinking_level="high",
                                                         tool_choice="none", reasoning_context="current_turn"))
    try:
        effective = runtime._compile_native_generation_policy(spec, source.policy, source, compiler, check_replay=False)
        req = replace(source, policy=effective)
        assert effective.native_policy_pin is not None
        public = request_to_payload(req)["policy"]
        assert public["thinking_level"] == "high" and public["reasoning_context"] == "current_turn"
        value = host._budget_value("endpoint", "", "", req)
        encoded, slots, pin = value[5]
        assert pin is effective.native_policy_pin
        assert slots == ()
        payload = json.loads(encoded)
        assert payload["policy"] == {"temperature": 0.5, "tool_choice": "none"}
        expected = host.measure_budget("endpoint", "", "", replace(req, policy=replace(effective)))
        assert expected == host.measure_budget("endpoint", "", "", req)
        for conflicting in (public, {"temperature": 0.5, "tool_choice": "none", "max_output_tokens": 1},
                            {"temperature": 0.5}, {"temperature": True, "tool_choice": "none"}):
            invalid = {**payload, "policy": conflicting}
            with pytest.raises(NativeBudgetError) as error:
                host._budget_receipt(host._require().measure_budget((*value[:5], (json.dumps(invalid), slots, pin), *value[6:])))
            assert error.value.code is BudgetCode.SCHEMA
        with pytest.raises(TypeError):
            host._require().measure_budget((*value[:5], (encoded, slots, object()), *value[6:]))
        with pytest.raises(NativeBudgetError) as error:
            host._budget_receipt(host._require().measure_budget((*value[:5], encoded, *value[6:])))
        assert error.value.code is BudgetCode.SCHEMA
        changed = replace(req, policy=replace(effective, max_output_tokens=17))
        assert changed.policy.native_policy_pin is None
        assert json.loads(host._budget_value("endpoint", "", "", changed)[5])["policy"]["max_output_tokens"] == 17
        assert host.measure_budget("endpoint", "", "", req) == expected
    finally:
        host.close()
        runtime.close()


def test_typed_budget_surface_omits_local_metadata_and_preserves_suffix(native_module, monkeypatch):
    from pal.llm.endpoint_spec import LLMEndpointSpec
    from pal.llm.ir import GenerationPolicyIR
    from pal.llm.native_model_service import BudgetCode, NativeBudgetError, NativeModelHost
    from pal.llm.runtime import EndpointResolver, LLMRuntime
    from pal.llm import native_model_service
    from tests.test_llm_runtime_ir import _Invoker, _Settings
    from tests.test_model_switch import endpoint
    from pal.shared.tool_protocol import ToolDefinitionIR

    if not getattr(native_module, "MODEL_BUDGET_SURFACE_ENABLED", False):
        pytest.skip("native typed budget surface required")
    ep = endpoint("endpoint", "offline", thinking_levels_blob=["off", "high"], default_thinking_level="off")
    spec = LLMEndpointSpec.from_value(ep)
    rt = LLMRuntime(EndpointResolver(endpoints=(ep,)), _Settings(), endpoint_invoker=_Invoker())
    host = NativeModelHost(native_module)
    source = replace(request(), policy=GenerationPolicyIR(128, temperature=0.25, thinking_level="high"),
                     model_hint="offline", logical_scope_id="scope", request_instructions="local request",
                     metadata={"prompt_ir": {"large_local_record": "x" * 50000}})
    try:
        policy = rt._compile_native_generation_policy(spec, source.policy, source, host.compile_policy, check_replay=False)
        req = replace(source, policy=policy)
        raw = host._budget_value("endpoint", "scope", "", req)
        typed = host._budget_value("endpoint", "scope", "", req, typed_surface=True)
        envelope = typed[5]
        assert len(envelope) == 8 and envelope[2] is policy.native_policy_pin
        assert envelope[3:] == (0.25, "auto", "offline", "scope", "local request")
        assert json.loads(envelope[0]) == json.loads(raw[5][0])["messages"]
        assert "large_local_record" not in envelope[0]
        binding = host._require()
        assert binding.measure_budget(raw) == binding.measure_budget(typed)
        with monkeypatch.context() as guard:
            guard.setattr(native_model_service, "semantic_request_envelope", lambda *_a, **_k: pytest.fail("typed budget rebuilt full envelope"))
            assert host.measure_budget("endpoint", "scope", "", req).estimate > 0
            empty = replace(req, messages=())
            no_suffix = host._budget_value("endpoint", "scope", "", empty, typed_surface=True)
            assert no_suffix[5][0] == "" and no_suffix[5][1] == ()
            assert host.measure_budget("endpoint", "scope", "", empty).estimate > 0
        for bad in (True, float("inf"), "0.25"):
            with pytest.raises(TypeError):
                binding.measure_budget((*typed[:5], (*envelope[:3], bad, *envelope[4:]), *typed[6:]))
        for suffix, code in (("{", BudgetCode.SYNTAX), ("{}", BudgetCode.SCHEMA)):
            value = (*typed[:5], (suffix, *envelope[1:]), *typed[6:])
            with pytest.raises(NativeBudgetError) as error:
                host._budget_receipt(binding.measure_budget(value))
            assert error.value.code is code
        with pytest.raises(TypeError):
            binding.measure_budget((*typed[:5], (*envelope[:2], object(), *envelope[3:]), *typed[6:]))
        extension = replace(req, metadata={"unknown_extension": {"owner_diagnostic": "local only"}})
        extended = host._budget_value("endpoint", "scope", "", extension, typed_surface=True)
        assert extended[5] == typed[5]
        extension_raw = host._budget_value("endpoint", "scope", "", extension, typed_surface=False)
        assert json.loads(extension_raw[5][0])["metadata"] == {}
        assert binding.measure_budget(extended) == binding.measure_budget(typed)
        inline_tool = replace(req, tools=(ToolDefinitionIR("test", "description", {"type": "object"}),))
        assert len(host._budget_value("endpoint", "scope", "", inline_tool, typed_surface=True)[5]) == 3
    finally:
        host.close()
        rt.close()


def test_compact_admission_limits_and_submission_receipts(native_module):
    from pal.llm.native_model_service import CompactAction as A
    from pal.llm.request_contracts import PreparedLLMRequest

    if not hasattr(native_module, "CompactAdmission"):
        pytest.skip("image predates compact admission")
    gate = native_module.CompactAdmission
    for count, maximum, standard, tail in product(range(7), (0, 3), (0, 2), (False, True)):
        attempt = gate(6, maximum, standard, False, tail)
        action, _, detail = attempt.source(count, 4)
        if count >= 6 or maximum and count > maximum:
            assert (action, detail) == (A.REFUSED, "Native compact source exceeds the model context window")
        elif tail and standard and count > standard:
            assert (action, detail) == (A.REFUSED, "Native compact tail exceeds the standard input tier")
        else:
            assert action == A.DESCRIBE
        assert attempt.failed(True) is False

    for target, estimate, exact in product((0, 3), range(5), range(5)):
        attempt = gate(6, 0, 0, True, False)
        assert attempt.source(2, 4)[0] == A.PREPARE_PENDING
        action = attempt.pending(estimate, target)[0]
        pending = PreparedLLMRequest(None, None, estimate, target)
        if pending.compact_required:
            assert action == A.COUNT_PENDING
            action, _, detail = attempt.pending_count(exact)
            if exact >= target:
                assert (action, detail) == (A.REFUSED, "Pending input already fills the next request budget")
                continue
        assert action == A.DESCRIBE
        action, budget, detail = attempt.described()
        if target:
            assert (action, budget) == (A.SUBMIT, target)
        else:
            assert (action, detail) == (A.REFUSED, "Native compact target input budget unavailable")

    for premium, possible in product((False, True), repeat=2):
        attempt = gate(6, 0, 1 if premium else 0, False, False)
        assert attempt.submitted()[0] == A.REFUSED
        assert attempt.source(2, 3)[0] == A.DESCRIBE
        assert attempt.described()[0] == A.SUBMIT
        assert attempt.failed(possible) is (premium and possible)
        assert attempt.described()[0] == A.REFUSED

    for count, same in product((2, 3, 4), (False, True)):
        attempt = gate(6, 0, 1, False, False)
        assert attempt.source(2, 3)[0] == A.DESCRIBE
        assert attempt.described()[0] == A.SUBMIT
        assert attempt.submitted()[0] == A.VERIFY_SUCCESSOR
        action, _, detail = attempt.successor(count, 3, same)
        if count > 3:
            assert (action, detail) == (A.REFUSED, "Native compact output exceeds the next request budget")
        elif not same:
            assert (action, detail) == (A.REFUSED, "Endpoint adapter changed during compaction; retry with the current binding")
        else:
            assert action == A.COMPLETE
        assert attempt.failed(False) is True

    attempt = gate(6, 0, 1, True, True)
    assert attempt.source(2, 3)[0] == A.PREPARE_PENDING
    assert attempt.pending(4, 3)[0] == A.COUNT_PENDING
    assert attempt.pending_count(3)[2] == "Pending input already fills the next request budget"
    for invalid in (True, -1, 2**64):
        with pytest.raises((TypeError, OverflowError)):
            gate(invalid, 0, 0, False, False)
    limit = 2**64 - 1
    assert gate(limit, 0, 0, False, False).source(limit - 1, limit)[:2] == (A.DESCRIBE, limit)


@pytest.mark.parametrize("affinity", [False, True])
def test_portal_native_compact_proposal_is_opaque_value(native_module, affinity):
    from pal.llm.native_model_service import NativeEndpointConfig, NativeModelHost
    from pal.shared.json_values import thaw_json

    if not getattr(native_module, "MODEL_SERVICE_ENABLED", False):
        pytest.skip("model-enabled native extension required")
    if affinity and not getattr(native_module, "MODEL_AUTOMATIC_CACHE_ENABLED", False):
        pytest.skip("automatic cache image required")
    seen = []
    output = [{"type": "compaction", "encrypted_content": "opaque-local"}]
    usage = {"input_tokens": 2, "output_tokens": 1}

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            seen.append((self.path, json.loads(self.rfile.read(int(self.headers["Content-Length"])))))
            payload = {"output": output, "usage": usage} if self.path.endswith("/compact") else {"input_tokens": 12}
            raw = json.dumps(payload).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(raw)))
            self.end_headers()
            self.wfile.write(raw)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    host = NativeModelHost(native_module)
    try:
        options = {"count_input": True, "compact": True}
        if affinity:
            options["cache_affinity"] = {"kind": "key_session", "profile": "legacy"}
        host.mount(NativeEndpointConfig("endpoint", "offline", f"http://127.0.0.1:{server.server_port}/v1",
                                       "openai_response", "aux", options=options, direct=True))
        req = request()
        assert host.count("endpoint", req, timeout_ms=3000) == 12
        assert host.count("endpoint", req, timeout_ms=3000) == 12
        proposal = host.compact("endpoint", req, target=2000, timeout_ms=3000)
        if hasattr(native_module, "read_compact_output"):
            from pal.foundation.native_ir_pin import NativeIRPin, NativeIRPinKind
            from pal.llm.ir import NativeCompactOutput
            assert isinstance(proposal.body, NativeCompactOutput) and proposal.body._items is None
            with pytest.raises(ValueError, match="invalid detached"):
                NativeIRPin(NativeIRPinKind.RESPONSE, proposal.body.pin.handle)
            with pytest.raises(ValueError, match="invalid detached"):
                NativeIRPin(NativeIRPinKind.COMPACT_OUTPUT, object())
            host.retire("endpoint")
            host.close()
        assert thaw_json(proposal.output) == output and thaw_json(proposal.usage) == usage
        assert proposal.output is proposal.output
        assert [path for path, _ in seen] == ["/v1/responses/input_tokens", "/v1/responses/compact"]
        source, compact = (body for _, body in seen)
        assert set(source) == {"model", "input"}
        # The compact endpoint retains key affinity but has no session_id.
        expected = dict(source)
        if affinity:
            from pal.llm.prompt_cache import _cache_key
            context = ShapeContext(WireShape.OPENAI_RESPONSE, "endpoint", "offline",
                                   capabilities={"prompt_cache": {"cache_profile": "legacy"}})
            expected["prompt_cache_key"] = _cache_key(req, context)
        assert compact == expected
    finally:
        host.close()
        server.shutdown()
        server.server_close()
        thread.join(timeout=2)


def test_pinned_compact_preambles_match_python_after_shutdown(native_module):
    from pal.llm.compaction import compact_covered_preamble
    from pal.llm.ir import TextPartIR
    from pal.llm.native_model_service import NativeAuxKind, NativeBudgetLimits, NativeEndpointConfig, NativeModelHost
    from pal.shared.json_values import thaw_json

    if not hasattr(native_module, "select_compact_prefix"):
        pytest.skip("pinned compact evidence required")
    config = NativeEndpointConfig("ep", "offline", "http://127.0.0.1:1/v1", "openai_response", "compact",
                                  options={"compact": True}, direct=True)
    host = NativeModelHost(native_module)
    limits = NativeBudgetLimits(32768, 0, 128, 0, 0, 0, False, False, False)
    base = request()
    def describe(lines):
        messages = (base.messages[0], *(replace(base.messages[1], parts=(TextPartIR(line),), message_id=f"d{i}")
                                       for i, line in enumerate(lines)), base.messages[-1])
        req = replace(base, messages=messages)
        seed = host.measure_budget("ep", "", "", req, limits=limits, retain_generate=True).generation_input
        return host.prepare_auxiliary("ep", req, config=config, kind=NativeAuxKind.DESCRIBE_COMPACT,
                                      timeout_ms=1000, measured_input=seed)

    stamp = "UTC context date: 2026-11-28"
    unicode_stamp = "UTC context date: 𝟐０٢६-１１-٢٨"
    pairs = [
        (("keep",), ("keep",)),
        ((stamp,), ()),
        ((stamp, stamp, "other"), ("other",)),
        (("keep\n\n" + unicode_stamp,), ("keep",)),
        (("keep\n\n" + stamp + "\n",), ("keep\n",)),
        ((stamp + "\n",), ("\n",)),
        (("prefix " + stamp,), ("prefix ",)),
        (("old\n\n" + stamp,), ("new",)),
        (("old\n\n" + stamp + "\n\n",), ("old\n\n",)),
        ((stamp.replace("2", "²"),), ()),
        ((stamp, "x", stamp), ("x", stamp)),
    ]
    try:
        receipts = [(describe(before), describe(after)) for before, after in pairs]
        host.retire("ep")
    finally:
        host.close()
    for source, successor in receipts:
        before, after = thaw_json(source.covered_prefix), thaw_json(successor.covered_prefix)
        assert thaw_json(source.select_prefix(successor).materialize()) == compact_covered_preamble(before, after)
        assert source.select_prefix(None).materialize() is source.covered_prefix
    with pytest.raises(TypeError):
        native_module.select_compact_prefix(object(), None)


def test_native_auxiliary_stream_poll_and_cancellation_join(native_module):
    import asyncio
    from pal.llm.native_model_invocation import _Stream
    from pal.llm.native_model_service import (
        NativeActivity, NativeAuxKind, NativeCompactionProposal, NativeCounted,
        NativeEndpointConfig, NativeModelHost, NativeStreamReceipt,
    )

    if not getattr(native_module, "MODEL_SERVICE_ENABLED", False):
        pytest.skip("model-enabled native extension required")
    seen = []
    delayed = threading.Event()
    release = threading.Event()

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            seen.append((self.path, body))
            if self.path.endswith("/compact"):
                delayed.set()
                release.wait(5)
                payload = {"output": [{"type": "compaction", "encrypted_content": "opaque"}]}
            else:
                payload = {"input_tokens": 42}
            raw = json.dumps(payload).encode()
            try:
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(raw)))
                self.end_headers()
                self.wfile.write(raw)
            except (BrokenPipeError, ConnectionResetError):
                pass

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    host = NativeModelHost(native_module)
    config = NativeEndpointConfig("endpoint", "offline", f"http://127.0.0.1:{server.server_port}/v1",
                                  "openai_response", "aux-poll", options={"count_input": True, "compact": True, "native_origin": "a" * 64}, direct=True)
    req = request()
    measured = None
    if host.retains_aux_input:
        from pal.llm.native_model_service import NativeBudgetLimits
        limits = NativeBudgetLimits(32768, 0, 128, 0, 0, 0, False, False, False)
        measured = host.measure_budget("endpoint", "", "", req, limits=limits, retain_generate=True).generation_input
        assert measured is not None

    def prepare(kind):
        receipt = host.prepare_auxiliary("endpoint", req, kind=kind, target=2000,
                                         timeout_ms=5000, config=config, poll=True, measured_input=measured)
        assert isinstance(receipt, NativeStreamReceipt)
        return _Stream(host, receipt.stream_id, receipt.poll_fd)

    async def run():
        abandoned = prepare(NativeAuxKind.COUNT)
        assert not seen
        abandoned.cancel()
        assert abandoned.close().is_detached
        assert not seen
        counted = prepare(NativeAuxKind.COUNT)
        assert not seen
        while True:
            receipt = await counted.pull_async()
            if not isinstance(receipt, NativeActivity):
                break
        assert isinstance(receipt, NativeCounted) and receipt.input_tokens == 42
        assert counted.close().is_detached
        cached = host.prepare_auxiliary("endpoint", req, kind=NativeAuxKind.COUNT,
                                        timeout_ms=3000, config=config, poll=True, measured_input=measured)
        assert isinstance(cached, NativeCounted) and cached.input_tokens == 42
        assert len(seen) == 1
        compact = prepare(NativeAuxKind.COMPACT)
        pull = asyncio.create_task(compact.pull_async())
        async with asyncio.timeout(3):
            while not delayed.is_set():
                await asyncio.sleep(.001)
        pull.cancel()
        pull.cancel()
        with pytest.raises(asyncio.CancelledError):
            await pull
        assert compact.close().is_detached
        release.set()
        result = prepare(NativeAuxKind.COMPACT)
        while True:
            receipt = await result.pull_async()
            if not isinstance(receipt, NativeActivity):
                break
        assert isinstance(receipt, NativeCompactionProposal)
        assert result.close().is_detached

        if host.prices_compact_source:
            from pal.llm.ir import TextPartIR
            from pal.llm.native_model_service import NativeBudgetError, NativeBudgetLimits, NativeCountMode, NativeSourceTier

            last = replace(req.messages[-1], parts=(TextPartIR("tier probe"),))
            source = replace(req, messages=(*req.messages[:-1], last))
            def price(standard, *, poll):
                limits = NativeBudgetLimits(1000, 0, 100, 0, standard, 1, False, True, False)
                seed = host.measure_budget("endpoint", "", "", source, limits=limits, retain_generate=True).generation_input
                return host.prepare_auxiliary("endpoint", source, kind=NativeAuxKind.COUNT,
                    mode=NativeCountMode.COMPACT_SOURCE_PRICE, timeout_ms=5000, config=config, poll=poll, measured_input=seed)

            sent = len(seen)
            with pytest.raises(NativeBudgetError):
                host.prepare_auxiliary("endpoint", source, kind=NativeAuxKind.COUNT, mode=NativeCountMode.COMPACT_SOURCE_PRICE,
                    timeout_ms=5000, config=config)
            assert len(seen) == sent
            # Both operations start cold and retain their own threshold across the pull.
            high = price(41, poll=False)
            equal = price(42, poll=True)
            assert isinstance(high, NativeStreamReceipt) and isinstance(equal, NativeStreamReceipt)
            sync = _Stream(host, high.stream_id, high.poll_fd)
            asynchronous = _Stream(host, equal.stream_id, equal.poll_fd)
            try:
                value = await asynchronous.pull_async()
                while isinstance(value, NativeActivity):
                    value = await asynchronous.pull_async()
                assert value == NativeSourceTier(False)
                value = sync.pull()
                while isinstance(value, NativeActivity):
                    value = sync.pull()
                assert value == NativeSourceTier(True)
            finally:
                assert asynchronous.close().is_detached
                assert sync.close().is_detached
            sent = len(seen)
            for standard in (0, 41, 42, 43):
                assert price(standard, poll=True) == NativeSourceTier(bool(standard and 42 > standard))
            assert len(seen) == sent

        if host.owns_compact:
            from pal.llm.ir import TextPartIR
            from pal.llm.native_model_service import (CompactAction, CompactControl, CompactCountStage, NativeBudgetLimits,
                                                      NativeCompactCount, NativeCountMode, NativeModelError)
            def seed_for(text, watermark=0, standard=30):
                last = replace(req.messages[-1], parts=(TextPartIR(text),))
                source = replace(req, messages=(*req.messages[:-1], last))
                limits = NativeBudgetLimits(1000, 0, 100, 0, standard, watermark, False, True, False)
                seed = host.measure_budget("endpoint", "", "", source, limits=limits, retain_generate=True).generation_input
                assert seed is not None
                return source, seed

            source, seed = seed_for("compact owner source")
            local, local_seed = seed_for("pending", 900, 900)
            refused, refused_seed = seed_for("pending over budget", 1)
            successor, successor_seed = seed_for("successor", 42)

            def open_count(attempt, stage, req, seed, *, poll=True):
                mode = NativeCountMode.COMPACT_SOURCE if stage is CompactCountStage.SOURCE else NativeCountMode.GENERATION
                return host.prepare_auxiliary("endpoint", req, kind=NativeAuxKind.COUNT, mode=mode,
                    config=config, timeout_ms=5000, poll=poll, measured_input=seed, compact_count=(attempt, stage))

            async def joined(receipt):
                if not isinstance(receipt, NativeStreamReceipt):
                    return receipt
                stream = _Stream(host, receipt.stream_id, receipt.poll_fd)
                try:
                    value = await stream.pull_async()
                    while isinstance(value, NativeActivity):
                        value = await stream.pull_async()
                    return value
                finally:
                    assert stream.close().is_detached

            if host.owns_compact_submit:
                from pal.llm.native_model_service import NativeCompactAdmissionError, NativeCompactionEvidence, OwnedCompactOp
                def owned(attempt, kind, req, seed, operation=None):
                    if operation is None:
                        operation = OwnedCompactOp.SUBMIT if kind is NativeAuxKind.COMPACT else OwnedCompactOp.DESCRIBE_SOURCE
                    return host.prepare_auxiliary("endpoint", req, kind=kind, config=config, timeout_ms=5000,
                        poll=True, measured_input=seed, owned_compact=(attempt, operation))

            if host.prepares_compact:
                from pal.llm.native_model_service import NativeCompactPreparation, NativeBudgetError
                observed = []
                combined_source, _ = seed_for("combined compact preparation")
                limits = NativeBudgetLimits(1000, 0, 100, 0, 30, 0, False, True, False)
                preparation = NativeCompactPreparation(False, False, observed.append)
                with pytest.raises(NativeBudgetError):
                    host.measure_budget("endpoint", "", "", combined_source, limits=limits._replace(verify=True),
                                        retain_generate=True, compact_preparation=preparation)
                assert not observed
                combined = host.measure_budget("endpoint", "", "", combined_source, limits=limits,
                                               retain_generate=True, compact_preparation=preparation)
                assert len(observed) == 1 and combined.generation_input is not None
                assert host.control_compact(observed[0], CompactControl.DESCRIBED)[0] == CompactAction.REFUSED
                assert (await joined(open_count(observed[0], CompactCountStage.SOURCE, combined_source,
                                                combined.generation_input))).step[0] == CompactAction.DESCRIBE
                assert host.finish_compact(observed[0], False) is False

            first = host.begin_compact(seed, pending=True, tail=False)
            abandoned = host.begin_compact(seed, pending=True, tail=False)
            assert host.control_compact(first, CompactControl.DESCRIBED)[0] == CompactAction.REFUSED
            with pytest.raises(NativeModelError):
                open_count(first, CompactCountStage.SOURCE, local, local_seed)
            with pytest.raises(NativeModelError):
                open_count(first, CompactCountStage.PENDING, local, local_seed)
            raw_first = open_count(first, CompactCountStage.SOURCE, source, seed)
            raw_abandoned = open_count(abandoned, CompactCountStage.SOURCE, source, seed)
            assert isinstance(raw_first, NativeStreamReceipt)
            assert isinstance(raw_abandoned, NativeStreamReceipt)
            with pytest.raises(NativeModelError):
                open_count(first, CompactCountStage.SOURCE, source, seed)
            # A live carrier is never retired implicitly: the owner refuses
            # the settlement until that exact stream has joined.
            with pytest.raises(RuntimeError, match="could not settle the failed attempt"):
                host.finish_compact(abandoned, False)
            second = host.begin_compact(seed, pending=True, tail=False)
            assert first != abandoned != second
            # The refusal retired nothing: the abandoned carrier still
            # delivers its own count, and reading it is what joins it.
            settled = await joined(raw_abandoned)
            assert isinstance(settled, NativeCompactCount) and settled.input_tokens == 42
            assert settled.step[0] == CompactAction.PREPARE_PENDING
            assert host.finish_compact(abandoned, False) is False
            value = await joined(raw_first)
            assert isinstance(value, NativeCompactCount) and value.input_tokens == 42
            assert value.step[0] == CompactAction.PREPARE_PENDING
            cached = open_count(second, CompactCountStage.SOURCE, source, seed)
            assert isinstance(cached, NativeCompactCount) and cached.step[0] == CompactAction.PREPARE_PENDING
            sent = len(seen)
            pending = open_count(first, CompactCountStage.PENDING, local, local_seed)
            assert isinstance(pending, NativeCompactCount) and pending.step[0] == CompactAction.DESCRIBE
            assert len(seen) == sent
            blocked = await joined(open_count(second, CompactCountStage.PENDING, refused, refused_seed))
            assert blocked.step[0] == CompactAction.REFUSED and blocked.input_tokens == 42
            assert host.finish_compact(second, False) is False
            if host.owns_compact_submit:
                assert isinstance(owned(first, NativeAuxKind.DESCRIBE_COMPACT, source, seed), NativeCompactionEvidence)
                assert isinstance(owned(first, NativeAuxKind.DESCRIBE_COMPACT, local, local_seed, OwnedCompactOp.DESCRIBE_PENDING), NativeCompactionEvidence)
                assert host.control_compact(first, CompactControl.SUBMITTED)[0] == CompactAction.REFUSED
                assert isinstance(await joined(owned(first, NativeAuxKind.COMPACT, source, seed)), NativeCompactionProposal)
            else:
                assert host.control_compact(first, CompactControl.DESCRIBED)[0] == CompactAction.SUBMIT
                assert host.control_compact(first, CompactControl.SUBMITTED)[0] == CompactAction.VERIFY_SUCCESSOR
            # The successor budget from this seed is the standard tier (30);
            # the counted value exceeds it. A different adapter cannot mask it.
            blocked = await joined(open_count(first, CompactCountStage.SUCCESSOR, successor, successor_seed))
            assert blocked.step[0] == CompactAction.REFUSED and blocked.input_tokens == 42
            assert "next request budget" in blocked.step[2]
            assert host.finish_compact(first, False) is True

            if host.owns_compact_submit:
                pending_attempt = host.begin_compact(seed, pending=True, tail=False)
                assert (await joined(open_count(pending_attempt, CompactCountStage.SOURCE, source, seed))).step[0] == CompactAction.PREPARE_PENDING
                assert (await joined(open_count(pending_attempt, CompactCountStage.PENDING, local, local_seed))).step[0] == CompactAction.DESCRIBE
                with pytest.raises(NativeCompactAdmissionError):
                    owned(pending_attempt, NativeAuxKind.DESCRIBE_COMPACT, local, local_seed, OwnedCompactOp.DESCRIBE_PENDING)
                assert isinstance(owned(pending_attempt, NativeAuxKind.DESCRIBE_COMPACT, source, seed), NativeCompactionEvidence)
                with pytest.raises(NativeCompactAdmissionError):
                    owned(pending_attempt, NativeAuxKind.DESCRIBE_COMPACT, source, seed)
                with pytest.raises(NativeCompactAdmissionError):
                    owned(pending_attempt, NativeAuxKind.COMPACT, source, seed)
                assert isinstance(owned(pending_attempt, NativeAuxKind.DESCRIBE_COMPACT, local, local_seed,
                                       OwnedCompactOp.DESCRIBE_PENDING), NativeCompactionEvidence)
                assert host.finish_compact(pending_attempt, False) is False

                attempt = host.begin_compact(seed, pending=False, tail=False)
                assert (await joined(open_count(attempt, CompactCountStage.SOURCE, source, seed))).step[0] == CompactAction.DESCRIBE
                with pytest.raises(NativeCompactAdmissionError):
                    owned(attempt, NativeAuxKind.COMPACT, source, seed)
                with pytest.raises(NativeCompactAdmissionError):
                    owned(attempt, NativeAuxKind.DESCRIBE_COMPACT, local, local_seed)
                assert isinstance(owned(attempt, NativeAuxKind.DESCRIBE_COMPACT, source, seed), NativeCompactionEvidence)
                sent = len(seen)
                with pytest.raises(NativeCompactAdmissionError):
                    owned(attempt, NativeAuxKind.COMPACT, local, local_seed)
                opened = owned(attempt, NativeAuxKind.COMPACT, source, seed)
                assert isinstance(opened, NativeStreamReceipt)
                with pytest.raises(NativeCompactAdmissionError):
                    owned(attempt, NativeAuxKind.COMPACT, source, seed)
                assert len(seen) == sent
                assert host.control_compact(attempt, CompactControl.SUBMITTED)[0] == CompactAction.REFUSED
                assert isinstance(await joined(opened), NativeCompactionProposal)
                assert host.control_compact(attempt, CompactControl.SUBMITTED)[0] == CompactAction.REFUSED
                assert host.finish_compact(attempt, False) is True

                attempt = host.begin_compact(seed, pending=False, tail=False)
                assert (await joined(open_count(attempt, CompactCountStage.SOURCE, source, seed))).step[0] == CompactAction.DESCRIBE
                assert isinstance(owned(attempt, NativeAuxKind.DESCRIBE_COMPACT, source, seed), NativeCompactionEvidence)
                opened = owned(attempt, NativeAuxKind.COMPACT, source, seed)
                with pytest.raises(RuntimeError, match="could not settle the failed attempt"):
                    host.finish_compact(attempt, False)
                # Closing the unread submission carrier joins it; only then
                # does the failed attempt settle.
                assert _Stream(host, opened.stream_id, opened.poll_fd).close().is_detached
                assert host.finish_compact(attempt, False) is False

            if host.owns_compact_replay:
                from pal.foundation.native_ir_pin import NativeIRPin, NativeIRPinKind
                from pal.llm.ir import LLMMessageIR, MessageRole, NativeCompactPayload, ReplayEnvelope, WireShape
                from pal.llm.native_model_service import NativeCompactDescription
                origin = "a" * 64
                route = (config.model_id, origin, "fixture-adapter")
                replay_source = replace(source, model_hint=config.model_id)
                replay_pending = replace(local, model_hint=config.model_id)
                replay_pending_seed = host.measure_budget("endpoint", "", "", replay_pending,
                    limits=NativeBudgetLimits(1000, 0, 100, 0, 900, 900, False, True, False), retain_generate=True).generation_input
                assert replay_pending_seed is not None
                dispositions = (True, False, None) if host.reuses_compact_successor else (True, False)
                for same_adapter in dispositions:
                    started = []
                    prepared = NativeCompactPreparation(True, False, started.append, route)
                    with pytest.raises(NativeModelError):
                        host.measure_budget("endpoint", "", "", source, limits=limits, retain_generate=True, compact_preparation=prepared)
                    assert not started
                    replay_seed = host.measure_budget("endpoint", "", "", replay_source, limits=limits,
                        retain_generate=True, compact_preparation=prepared).generation_input
                    assert replay_seed is not None and len(started) == 1
                    attempt = started[0]
                    with pytest.raises(NativeCompactAdmissionError):
                        host.complete_compact_replay(attempt, same_adapter=True)
                    assert (await joined(open_count(attempt, CompactCountStage.SOURCE, replay_source, replay_seed))).step[0] == CompactAction.PREPARE_PENDING
                    assert (await joined(open_count(attempt, CompactCountStage.PENDING, replay_pending, replay_pending_seed))).step[0] == CompactAction.DESCRIBE
                    with pytest.raises(NativeCompactAdmissionError):
                        owned(attempt, NativeAuxKind.DESCRIBE_COMPACT, replay_pending, replay_pending_seed, OwnedCompactOp.DESCRIBE_PENDING)
                    evidence = owned(attempt, NativeAuxKind.DESCRIBE_COMPACT, replay_source, replay_seed)
                    assert isinstance(evidence, NativeCompactDescription) and evidence.step[0] == CompactAction.DESCRIBE
                    evidence = owned(attempt, NativeAuxKind.DESCRIBE_COMPACT, replay_pending, replay_pending_seed, OwnedCompactOp.DESCRIBE_PENDING)
                    assert isinstance(evidence, NativeCompactDescription) and evidence.step[0] == CompactAction.SUBMIT
                    proposal = await joined(owned(attempt, NativeAuxKind.COMPACT, replay_source, replay_seed))
                    assert isinstance(proposal, NativeCompactionProposal) and proposal.marker_pin is not None
                    assert proposal.marker_pin.kind is NativeIRPinKind.COMPACT_MARKER
                    with pytest.raises(ValueError):
                        NativeIRPin(NativeIRPinKind.COMPACT_MARKER, proposal.body.pin.handle)
                    marker = host.compact_marker_from_pin(proposal.marker_pin.handle, "endpoint", config.model_id)
                    assert "input_token_upper_bound" not in marker
                    with pytest.raises(NativeCompactAdmissionError):
                        host.complete_compact_replay(attempt, same_adapter=True)
                    bare = replace(successor, model_hint=config.model_id)
                    next_limits = NativeBudgetLimits(1000, 0, 100, 0, 0, 42, False, True, False)
                    bare_seed = host.measure_budget("endpoint", "", "", bare, limits=next_limits, retain_generate=True).generation_input
                    sent = len(seen)
                    with pytest.raises(NativeModelError):
                        open_count(attempt, CompactCountStage.SUCCESSOR, bare, bare_seed)
                    assert len(seen) == sent
                    replay = ReplayEnvelope(WireShape.OPENAI_RESPONSE, "endpoint", config.model_id, NativeCompactPayload(proposal.body, marker))
                    seed_message = LLMMessageIR(MessageRole.ASSISTANT, replay=replay, semantic_kind="conversation_continuity")
                    if getattr(native_module, "HISTORY_PINNED_RANGE_ENABLED", False):
                        from pal.llm.ir import NativeCompactOutput, NativeSealedCompactMarker
                        from pal.llm.serde import message_to_payload
                        from pal.memory.native_turn_storage import _pinned_history_wire
                        def no_read(*_):
                            pytest.fail("pinned compact history read through Python")
                        with pytest.MonkeyPatch.context() as patch:
                            patch.setattr(NativeCompactOutput, "materialize", no_read)
                            patch.setattr(NativeSealedCompactMarker, "__getitem__", no_read)
                            shell = _pinned_history_wire(seed_message, seed_message)
                            assert shell is not None
                            result = native_module.compose_history_ranges((shell,))
                            assert result[0] == 0 and result[2] == (seed_message.message_id,), result[:2]
                            forged = json.loads(shell[1]); forged["replay"]["endpoint_id"] = "wrong"
                            refusal = native_module.compose_history_ranges(((shell[0], json.dumps(forged), shell[2]),))
                            assert refusal[0] != 0 and refusal[3] is None
                        status, detail, body = native_module.read_compact_input(result[3])
                        assert status == 0, detail
                        assert json.loads(body) == [message_to_payload(seed_message)]
                    exact = replace(bare, messages=(seed_message, bare.messages[-1]))
                    from pal.shared.json_values import thaw_json
                    for field, replacement in (
                        ("output", [{"type": "compaction", "encrypted_content": "different"}]),
                        ("_pal_compaction", {**thaw_json(marker), "adapter": "different"}),
                    ):
                        altered = replace(replay, payload={**thaw_json(replay.payload), field: replacement})
                        wrong = replace(exact, messages=(replace(seed_message, replay=altered), bare.messages[-1]))
                        wrong_seed = host.measure_budget("endpoint", "", "", wrong, limits=next_limits, retain_generate=True).generation_input
                        with pytest.raises(NativeModelError, match="invalid_request"):
                            open_count(attempt, CompactCountStage.SUCCESSOR, wrong, wrong_seed)
                    assert len(seen) == sent
                    if host.reuses_compact_successor and same_adapter is not False:
                        from pal.llm.native_model_service import NativeCompactSuccessorContext
                        guard = {"endpoint_id": "endpoint", "model_id": config.model_id, "wire_shape": "openai_response",
                                 "route_origin": origin, "bindings": [], "aliases": [], "thinking_levels": ["off"],
                                 "effort_updates": False, "check_route": True, "check_payload": True}
                        # The pending request was admitted with a large target.
                        # Recompute the successor's tier: a compact pricing
                        # allowance permits the physical window, while an
                        # ordinary one-token standard must refuse count=42.
                        context = NativeCompactSuccessorContext("", "", guard,
                            next_limits._replace(standard=1, compact=same_adapter is True))
                        with pytest.raises(NativeBudgetError):
                            host.open_owned_successor(attempt, replace(context, guard={}), config, timeout_ms=5000, poll=True)
                        with pytest.raises(NativeBudgetError):
                            host.open_owned_successor(attempt, replace(context, limits=next_limits._replace(verify=True)),
                                config, timeout_ms=5000, poll=True)
                        with pytest.raises(NativeModelError):
                            host.open_owned_successor(attempt, context, replace(config, model_id="wrong"), timeout_ms=5000, poll=True)
                        assert len(seen) == sent
                        receipt = await joined(host.open_owned_successor(attempt, context, config, timeout_ms=5000, poll=True))
                        if same_adapter is None:
                            assert receipt.step[0] == CompactAction.REFUSED and receipt.input_tokens == 42
                            assert "next request budget" in receipt.step[2]
                            assert host.finish_compact(attempt, False) is True
                            continue
                        assert receipt.step[0] == CompactAction.CHECK_BINDING and receipt.input_tokens == 42
                        with pytest.raises(NativeModelError):
                            host.open_owned_successor(attempt, context, config, timeout_ms=5000, poll=True)
                    else:
                        exact_seed = host.measure_budget("endpoint", "", "", exact, limits=next_limits, retain_generate=True).generation_input
                        assert (await joined(open_count(attempt, CompactCountStage.SUCCESSOR, exact, exact_seed))).step[0] == CompactAction.CHECK_BINDING
                    assert host.control_compact(attempt, CompactControl.COMPLETE_BINDING, same_adapter=True)[0] == CompactAction.REFUSED
                    if same_adapter:
                        final = host.complete_compact_replay(attempt, same_adapter=True)
                        bound = host.compact_marker_from_pin(final, "endpoint", config.model_id)
                        assert bound["input_token_upper_bound"] == 42 and "input_token_upper_bound" not in marker
                    else:
                        with pytest.raises(NativeCompactAdmissionError, match="adapter changed"):
                            host.complete_compact_replay(attempt, same_adapter=False)
                        assert host.finish_compact(attempt, False) is True
                    with pytest.raises(NativeCompactAdmissionError):
                        host.complete_compact_replay(attempt, same_adapter=True)

            attempts = [host.begin_compact(seed, pending=False, tail=False) for _ in range(16)]
            with pytest.raises(NativeModelError):
                host.begin_compact(seed, pending=False, tail=False)
            if host.prepares_compact:
                observed.clear()
                with pytest.raises(NativeModelError):
                    host.measure_budget("endpoint", "", "", source, limits=limits, retain_generate=True,
                                        compact_preparation=preparation)
                assert not observed
            assert all(host.finish_compact(attempt, False) is False for attempt in attempts)

        if host.joins_budget_count:
            from pal.llm.native_model_service import NativeBudgetCounted, NativeBudgetLimits

            def budget_count(standard, text, *, poll):
                from pal.llm.ir import TextPartIR
                last = replace(req.messages[-1], parts=(TextPartIR(text),))
                source = replace(req, messages=(*req.messages[:-1], last))
                limits = NativeBudgetLimits(1000, 0, 100, 0, standard, 1, True, True, True)
                plan = host.measure_budget("endpoint", "scope", "boundary", source, limits=limits).plan
                assert plan is not None and plan.terms is not None
                return host.prepare_auxiliary("endpoint", source, kind=NativeAuxKind.COUNT,
                    timeout_ms=5000, config=config, poll=poll, budget_plan=plan)

            first = budget_count(20, "first input", poll=False)
            second = budget_count(100, "second input", poll=True)
            assert isinstance(first, NativeStreamReceipt) and isinstance(second, NativeStreamReceipt)
            sync = _Stream(host, first.stream_id, first.poll_fd)
            asynchronous = _Stream(host, second.stream_id, second.poll_fd)
            try:
                value = await asynchronous.pull_async()
                while isinstance(value, NativeActivity):
                    value = await asynchronous.pull_async()
                assert value == NativeBudgetCounted(42, 1, False)
                value = sync.pull()
                while isinstance(value, NativeActivity):
                    value = sync.pull()
                assert value == NativeBudgetCounted(42, 900, True)
            finally:
                assert asynchronous.close().is_detached
                assert sync.close().is_detached
            sent = len(seen)
            assert budget_count(100, "first input", poll=False) == NativeBudgetCounted(42, 1, False)
            assert len(seen) == sent

    try:
        asyncio.run(run())
    finally:
        release.set()
        host.close()
        server.shutdown()
        server.server_close()
        thread.join(timeout=2)


def test_runtime_native_provider_count_uses_ff_program(native_module, monkeypatch):
    import asyncio
    from pal.llm import model_adapter
    from pal.llm.contracts import LLMPreflightRequest
    from pal.llm.endpoint import ShapeEndpointInvoker
    from pal.llm.native_model_invocation import NativeProjectionBridge, NativePull
    from pal.llm.native_model_service import NativeModelHost
    from pal.llm.runtime import EndpointResolver, LLMRuntime, _run_native_async
    from pal.llm.transport import DirectEndpointTransport
    from pal.llm.transport_contracts import LLMStreamControl
    from tests.test_model_switch import endpoint, Settings

    if not getattr(native_module, "MODEL_SERVICE_ENABLED", False):
        pytest.skip("model-enabled native extension required")
    seen = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            seen.append((self.path, json.loads(self.rfile.read(int(self.headers["Content-Length"])))))
            if self.path.endswith("/input_tokens"):
                raw = b'{"input_tokens":12}'
            else:
                raw = json.dumps({"id": "local", "status": "completed",
                    "output": [{"type": "message", "role": "assistant", "content": [{"type": "output_text", "text": "ok"}]}],
                    "usage": {"input_tokens": 12, "output_tokens": 2}}).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(raw)))
            self.end_headers()
            self.wfile.write(raw)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    ep = endpoint("endpoint", "offline", base_url=f"http://127.0.0.1:{server.server_port}/v1",
                  provider="test", transport="http", capabilities_blob={}, context_window=256,
                  max_output_tokens=64, thinking_levels_blob=["off"], default_thinking_level="off",
                  supports_streaming=False, supports_response_continuation=False)
    original_counter = model_adapter.counting_shape
    monkeypatch.setattr(model_adapter, "counting_shape",
                        lambda spec: WireShape.OPENAI_RESPONSE if spec.endpoint_id == "endpoint" else original_counter(spec))
    host = NativeModelHost(native_module)
    invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=lambda _: "offline"),
        native_model_host=host, native_projection_bridge=NativeProjectionBridge(host, direct=True))
    runtime = LLMRuntime(EndpointResolver(endpoints=(ep,)), Settings("endpoint"), endpoint_invoker=invoker, safety_margin_tokens=32)
    req = replace(request(), logical_scope_id="scope", tools=(ToolDefinitionIR("read", "offline", {"type": "object"}),))
    control = LLMStreamControl()
    effects = []
    original_execute = NativePull.execute

    async def observe(effect):
        effects.append(effect)
        await original_execute(effect)

    def forbidden(*args, **kwargs):
        pytest.fail("direct native Count entered Python wire/worker path")

    monkeypatch.setattr(NativePull, "execute", observe)
    monkeypatch.setattr(invoker, "encode_request", forbidden)
    monkeypatch.setattr(invoker, "invoke_operation", forbidden)
    monkeypatch.setattr(runtime, "_count_native_input_legacy", forbidden)
    if host.plans_budget:
        monkeypatch.setattr(runtime, "_physical_input_budget", forbidden)
    if host.joins_budget_count:
        monkeypatch.setattr(host, "settle_budget", forbidden)
    if host.retains_count_input:
        original_count = runtime._count_native_program

        def count_without_python_encoding(endpoint, source, **kwargs):
            assert kwargs["budget_plan"].source() is source
            with monkeypatch.context() as guard:
                guard.setattr(NativeModelHost, "_encode_right", staticmethod(forbidden))
                guard.setattr(host, "prepare_auxiliary", forbidden)
                return (yield from original_count(endpoint, source, **kwargs))

        monkeypatch.setattr(runtime, "_count_native_program", count_without_python_encoding)
    monkeypatch.setattr(asyncio, "to_thread", forbidden)
    budget_receipts = []
    original_budget = runtime._budget_program
    def record_budget(*args, **kwargs):
        result = yield from original_budget(*args, **kwargs)
        budget_receipts.append(result)
        return result
    monkeypatch.setattr(runtime, "_budget_program", record_budget)

    async def run():
        advice = await runtime.preflight(LLMPreflightRequest(request=req))
        assert advice.breakdown["estimated_input_tokens"] == 12
        assert advice.breakdown["budget_source"] == "provider"
        assert effects and len(seen) == 1
        result = await _run_native_async(runtime._compile_request_program(ep, req, stream_control=control, poll_native=True))
        assert result.estimated_input_tokens == 12
        assert result.budget_details["budget_source"] == "provider"
        assert not control.provider_started
        assert effects and len(seen) == 1
        again = await _run_native_async(runtime._compile_request_program(ep, req, stream_control=control, poll_native=True))
        assert again.estimated_input_tokens == 12 and len(seen) == 1
        expected = count_payload(WireShape.OPENAI_RESPONSE, codec_for_shape(WireShape.OPENAI_RESPONSE).encode(
            result.request, ShapeContext(WireShape.OPENAI_RESPONSE, "endpoint", "offline")).payload)
        assert seen[0] == ("/v1/responses/input_tokens", expected)
        from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR
        changed = replace(req, messages=(*req.messages, LLMMessageIR(MessageRole.USER, (TextPartIR("new input"),))))
        submissions = []
        updates = [update async for update in runtime.generate(changed, on_submitted=submissions.append)]
        assert updates[-1].response.text == "ok", (seen, [(v.estimated_input_tokens, v.target_input_budget, v.budget_details) for v in budget_receipts])
        assert [path for path, _ in seen] == ["/v1/responses/input_tokens", "/v1/responses/input_tokens", "/v1/responses"]
        assert len(submissions) == 1
        if host.retains_generate_input:
            assert all(item.generation_input is None for item in budget_receipts[:-1])
            assert budget_receipts[-1].generation_input.source() is budget_receipts[-1].request

        if host.retains_count_input:
            await check_pinned_counts()

    async def check_pinned_counts():
        from pal.llm.ir import NativeHistoryProjection, NativeProjectedMessages, NativeRightMessages, TextPartIR
        from pal.llm.native_model_service import (FailureKind, NativeAuxKind, NativeBudgetCounted, NativeBudgetError,
                                                  NativeBudgetLimits, NativeModelError, SubmissionExtent)
        from pal.memory.native_turn_storage import native_turn_table_factory
        from pal.memory.turn_ir import L1TurnIR, L1TurnStore

        store = L1TurnStore(table_factory=native_turn_table_factory(native_module))
        turn = L1TurnIR("active", (req.messages[2],))
        store.append(turn)
        selected = store.native_active_projection(turn)
        assert selected is not None
        preamble = (req.messages[0],)
        limits = NativeBudgetLimits(1000, 0, 100, 0, 20, 1, True, True, True)

        def plan(source):
            return host.measure_budget("endpoint", source.logical_scope_id, "", source, limits=limits).plan

        async def count(source, budget):
            return await _run_native_async(invoker.native_auxiliary_program(ep, source, kind=NativeAuxKind.COUNT,
                poll_native=True, budget_plan=budget))

        for scope, with_left in (("scope", False), ("scope", True), ("", True)):
            tail = replace(req.messages[-1], parts=(TextPartIR(f"tail-{scope}-{with_left}"),),
                           metadata={"conversation_origin": "local"})
            right = NativeRightMessages(selected.batch, (tail,), forbidden)
            full = (*selected.projected_right(), tail)
            source = replace(req, logical_scope_id=scope, messages=right)
            if with_left:
                view = NativeProjectedMessages(preamble, (), right, forbidden)
                source = replace(source, messages=view, native_history_projection=NativeHistoryProjection(1, (), view))
                full = (*preamble, *full)
            measured = host.measure_budget("endpoint", scope, "", source, limits=limits, retain_generate=True)
            budget = measured.plan
            assert budget is not None and budget.source() is source
            before = len(seen)
            with pytest.raises(NativeBudgetError):
                await count(replace(source), budget)
            assert len(seen) == before
            with monkeypatch.context() as guard:
                guard.setattr(NativeModelHost, "_encode_right", staticmethod(forbidden))
                assert isinstance(await count(source, budget), NativeBudgetCounted)
            expected_wire = codec_for_shape(WireShape.OPENAI_RESPONSE).encode(
                replace(req, messages=full), ShapeContext(WireShape.OPENAI_RESPONSE, "endpoint", "offline")).payload
            expected = count_payload(WireShape.OPENAI_RESPONSE, expected_wire)
            assert seen[before:] == [("/v1/responses/input_tokens", expected)]
            if host.retains_generate_input:
                assert measured.generation_input.source() is source
                with monkeypatch.context() as guard:
                    guard.setattr(NativeModelHost, "_encode_right", staticmethod(forbidden))
                    response, _ = invoker.invoke(ep, source, generation_input=measured.generation_input)
                assert response.text == "ok"
                assert seen[before + 1:] == [("/v1/responses", expected_wire)]
            assert not right.materialized

        annotated = replace(req, messages=(replace(req.messages[-1], metadata={"new_owner_field": True}),))
        before = len(seen)
        await count(annotated, plan(annotated))
        assert len(seen) == before + 1 and "new_owner_field" not in json.dumps(seen[-1][1])
        bad = replace(req, messages=(replace(req.messages[-1], metadata={"preserve_replay_for_output_recovery": True}),))
        before = len(seen)
        with pytest.raises(NativeModelError) as rejected:
            await count(bad, plan(bad))
        assert rejected.value.failure.kind is FailureKind.UNSUPPORTED
        assert rejected.value.failure.extent is SubmissionExtent.NOT_SUBMITTED
        assert len(seen) == before

    try:
        asyncio.run(run())
    finally:
        runtime.close()
        server.shutdown()
        server.server_close()
        thread.join(timeout=2)


@pytest.mark.parametrize("split", [False, True])
@pytest.mark.parametrize("preamble_matches", [False, True])
def test_responses_native_window_and_effort_wire_parity(native_module, split, preamble_matches):
    from pal.shared.json_values import thaw_json
    from pal.llm.ir import LLMMessageIR, MessageRole, ReplayEnvelope, TextPartIR, ThinkingLevel
    from pal.llm.native_model_service import (
        NativeActivity, NativeAuxKind, NativeComplete, NativeCompactionProposal, NativeCounted,
        NativeCountMode, NativeEndpointConfig, NativeModelError, NativeModelHost,
        FailureKind, SubmissionExtent,
    )
    from tests.isolated_demo.developer.test_native_lr_projection import response

    if not getattr(native_module, "MODEL_SERVICE_ENABLED", False):
        pytest.skip("model-enabled native extension required")
    shape = WireShape.OPENAI_RESPONSE
    origin = "a" * 64
    ctx = ShapeContext(shape, "endpoint", "gpt-6.2-sol",
                         base_url="https://api.openai.com/v1", route_origin=origin)
    seen = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            seen.append((self.path, json.loads(self.rfile.read(int(self.headers["Content-Length"])))))
            if self.path.endswith("/input_tokens"):
                value = {"input_tokens": 42}
            elif self.path.endswith("/compact"):
                value = {"output": [{"type": "compaction", "encrypted_content": "new"}]}
            else:
                value = response(shape)
            raw = json.dumps(value).encode()
            self.send_response(200)
            self.send_header("Content-Length", str(len(raw)))
            self.send_header("Content-Type", "application/json")
            self.end_headers()
            self.wfile.write(raw)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    host = NativeModelHost(native_module)
    try:
        config = NativeEndpointConfig("endpoint", ctx.model_id, f"http://127.0.0.1:{server.server_port}/v1",
            shape.value, "window", options={"count_input": True, "compact": True,
                "native_origin": origin, "effort_updates": True, "thinking_levels": ["off", "low", "high"],
                "instructions": True, "reasoning_context": True, "sampling_policy": "unsupported"}, direct=True)
        host.mount(config)
        base = request()
        system, developer = (replace(m, prompt_region=PromptRegionIR.STABLE_SYSTEM) for m in base.messages[:2])
        matching = replace(base, messages=(system, developer))
        covered = codec_for_shape(shape).encode(matching, ctx).payload["input"]
        if not preamble_matches:
            developer = replace(developer, parts=(TextPartIR("Different preamble: UTC today"),))
        # Echoed logical preamble, arbitrary unknown provider fields and
        # historical tool items are values, never new semantic effects.
        echoed = {"role": "developer", "content": [{"type": "input_text", "text": "echo"}]}
        output = [
            {"type": "compaction", "encrypted_content": "opaque", "future_schema": {"keep": [1, True]}},
            {"type": "function_call", "call_id": "historic", "name": "read", "arguments": "{}"},
            {"type": "function_call_output", "call_id": "historic", "output": "past"},
            echoed,
            {"type": "configuration_update", "reasoning": {"effort": "low"}},
        ]
        def window(identifier, prefix, items, pin=None):
            marker = {"version": 1, "origin": origin, "covered_prefix": prefix}
            if pin is not None:
                marker["pal_effort_pin"] = pin
            return LLMMessageIR(MessageRole.ASSISTANT, (), message_id=identifier,
                semantic_kind="conversation_continuity", prompt_region=PromptRegionIR.SETTLED_HISTORY,
                replay=ReplayEnvelope(shape, "endpoint", ctx.model_id, {"_pal_compaction": marker, "output": items}))
        first = window("w1", covered, output, {"base": "high", "effective": "low"})
        # The filtered compact configuration update is still a semantic
        # adjacency barrier. Do not incorrectly suppress the echoed preamble.
        second = window("w2", [echoed], [{"type": "compaction", "encrypted_content": "second"}])
        user = replace(base.messages[-1], prompt_region=PromptRegionIR.ACTIVE_INPUT,
            metadata={"pal_effort_update": {"endpoint_id": "endpoint", "model_id": ctx.model_id,
                "wire_shape": shape.value, "route_origin": origin, "effort": "high"}})
        whole = replace(base, messages=(system, developer, first, second, user), logical_scope_id="window",
                        request_instructions="temporary instructions",
                        policy=replace(base.policy, thinking_level=ThinkingLevel.HIGH, reasoning_context="all_turns"))
        left = None
        if split:
            left = host.prepare_left("endpoint", "window", (system,))
            # Stage and cancel a request to seal the first segment alone.
            # The next publication extends that exact native cache entry.
            staged = host.generate("endpoint", replace(whole, messages=(developer, first, second, user)),
                                   "staged", stream=False, timeout_ms=3000, left=left)
            host.cancel(staged.stream_id)
            host.close_stream(staged.stream_id)
            left = host.prepare_left("endpoint", "window", (developer,), base=left, append=True)
            # Prove the seam also works when a window itself is frozen.
            staged = host.generate("endpoint", replace(whole, messages=(first, second, user)),
                                   "staged2", stream=False, timeout_ms=3000, left=left)
            host.cancel(staged.stream_id)
            host.close_stream(staged.stream_id)
            left = host.prepare_left("endpoint", "window", (first,), base=left, append=True)
        assert not seen

        def finish(receipt, cls):
            if isinstance(receipt, NativeCounted):
                assert cls is NativeCounted
                return receipt
            try:
                for _ in range(100):
                    item = host.next(receipt.stream_id)
                    if isinstance(item, NativeActivity):
                        continue
                    if isinstance(item, cls):
                        return item
                    assert isinstance(item, (NativeComplete,)) or cls is NativeComplete, item
                raise AssertionError("missing terminal")
            finally:
                host.close_stream(receipt.stream_id)

        for effort in (ThinkingLevel.HIGH, ThinkingLevel.LOW, ThinkingLevel.HIGH):
            current = replace(whole, policy=replace(whole.policy, thinking_level=effort))
            right = replace(current, messages=current.messages[3:]) if split else current
            wire = codec_for_shape(shape).encode(current, ctx).payload
            evidence = host.prepare_auxiliary("endpoint", right, kind=NativeAuxKind.DESCRIBE_COMPACT, timeout_ms=3000, left=left)
            prefix = codec_for_shape(shape).encode(replace(current, messages=(system, developer)), ctx).payload["input"]
            assert thaw_json(evidence.covered_prefix) == prefix and evidence.effective_effort == "high"
            generation = host.generate("endpoint", right, "generated", stream=False,
                                       timeout_ms=3000, left=left, expected_wire=wire)
            finish(generation, NativeComplete)
            assert seen[-1][1] == wire
            expected_compact = {"model": ctx.model_id, "input":
                                [item for item in wire["input"] if item.get("type") != "configuration_update"]}
            assert echoed in expected_compact["input"]
            if preamble_matches:
                assert not any(item in covered for item in expected_compact["input"])
            else:
                assert expected_compact["input"][0] == covered[0]
            for mode, expected in ((NativeCountMode.GENERATION, count_payload(shape, wire)),
                                   (NativeCountMode.COMPACT_SOURCE, expected_compact)):
                start = len(seen)
                counted = host.prepare_auxiliary("endpoint", right, kind=NativeAuxKind.COUNT, mode=mode, timeout_ms=3000, left=left)
                assert finish(counted, NativeCounted).input_tokens == 42
                if len(seen) != start:
                    assert seen[-1][1] == expected
            proposal = host.prepare_auxiliary("endpoint", right, kind=NativeAuxKind.COMPACT, target=1000, timeout_ms=3000, left=left)
            assert finish(proposal, NativeCompactionProposal).output[0]["encrypted_content"] == "new"
            assert seen[-1][1] == expected_compact

        # An invalid effort in opaque output remains a refusal even when
        # followed by a valid update and even after caching a prior success.
        invalid = window("invalid", [], [{"type": "compaction", "encrypted_content": "opaque"},
            {"type": "configuration_update", "reasoning": {"effort": "unknown"}}])
        bad = replace(whole, messages=(*whole.messages[:3], invalid, user))
        right = replace(bad, messages=bad.messages[3:]) if split else bad
        before = len(seen)
        with pytest.raises(NativeModelError) as rejected:
            host.prepare_auxiliary("endpoint", right, kind=NativeAuxKind.DESCRIBE_COMPACT, timeout_ms=3000, left=left)
        assert rejected.value.failure.kind is FailureKind.INVALID_REQUEST
        assert rejected.value.failure.extent is SubmissionExtent.NOT_SUBMITTED
        assert len(seen) == before

        # A foreign origin or effort binding cannot get as far as submission.
        wrong = replace(user, metadata={"pal_effort_update": {**user.metadata["pal_effort_update"], "route_origin": "b"*64}})
        bad = replace(whole, messages=(*whole.messages[:-1], wrong))
        right = replace(bad, messages=bad.messages[3:]) if split else bad
        before = len(seen)
        with pytest.raises(NativeModelError) as rejected:
            host.generate("endpoint", right, "wrong", stream=False, timeout_ms=3000, left=left)
        assert rejected.value.failure.kind is FailureKind.UNSUPPORTED
        assert rejected.value.failure.extent is SubmissionExtent.NOT_SUBMITTED
        assert len(seen) == before
        wrong_window = replace(second, replay=replace(second.replay, payload={**second.replay.payload,
            "_pal_compaction": {**second.replay.payload["_pal_compaction"], "origin": "c" * 64}}))
        bad = replace(whole, messages=(*whole.messages[:3], wrong_window, user))
        right = replace(bad, messages=bad.messages[3:]) if split else bad
        with pytest.raises(NativeModelError) as rejected:
            host.generate("endpoint", right, "foreign", stream=False, timeout_ms=3000, left=left)
        assert rejected.value.failure.extent is SubmissionExtent.NOT_SUBMITTED
        assert len(seen) == before
    finally:
        host.close()
        server.shutdown()
        server.server_close()
        thread.join(timeout=2)


@pytest.mark.parametrize(("frozen", "with_pending", "authored_hook", "dynamic_policy"),
                         [(False, True, False, False), (True, True, False, False), (False, False, False, False),
                          (False, True, True, False), (False, True, False, True), (False, True, "subclass", False)],
                         ids=["False", "True", "no-pending", "authored-hook", "dynamic-policy", "subclass-hook"])
def test_runtime_native_compact_matches_compatibility_without_wire_or_worker(native_module, monkeypatch, caplog, frozen, with_pending, authored_hook, dynamic_policy):
    import asyncio
    import logging
    from pal.llm import cache_capabilities, effort_updates, model_adapter
    from pal.llm.compaction import NATIVE_WINDOW_KEY, native_origin
    from pal.llm.endpoint import ShapeEndpointInvoker
    from pal.llm.ir import LLMMessageIR, MessageRole, TextPartIR, ThinkingLevel
    from pal.llm.native_model_invocation import NativeProjectionBridge, NativePull
    from pal.llm.native_model_service import NativeModelHost
    from pal.llm.runtime import EndpointResolver, LLMRuntime
    from pal.llm.shapes.base import _JSONFrame
    from pal.llm.transport import DirectEndpointTransport
    from pal.shared.json_values import thaw_json
    from tests.test_model_compaction_strategies import OperationTransport, native_output
    from tests.test_model_switch import endpoint, Settings

    if not getattr(native_module, "MODEL_SERVICE_ENABLED", False):
        pytest.skip("model-enabled native extension required")
    caplog.set_level(logging.INFO, logger="pal.llm.endpoint")
    seen = []
    transforms = [{"id": "r1", "action": "removed", "type": "reasoning", "reason": "prefix_mismatch"}]
    compact_output = native_output() + [{"type": "reasoning", "id": "r2", "encrypted_content": "opaque-secret"}]
    compact_value = {"output": compact_output, "usage": {"input_tokens": 80, "output_tokens": 41},
                     "id": "cmp_fixture", "model": "gpt-6.2-sol", "input_transformations": transforms}
    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            seen.append((self.path, json.loads(self.rfile.read(int(self.headers["Content-Length"])))))
            raw = json.dumps(compact_value if self.path.endswith("/compact") else {"input_tokens": 41}).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(raw)))
            self.end_headers()
            self.wfile.write(raw)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    url = f"http://127.0.0.1:{server.server_port}/v1"
    ep = endpoint("endpoint", "gpt-6.2-sol", base_url=url, transport="http",
                  capabilities_blob={"prompt_cache": {"enabled": False}} if frozen else {}, thinking_levels_blob=["low", "high"], default_thinking_level="high")
    counting_shape = model_adapter.counting_shape
    supports_compact = model_adapter.supports_native_compaction
    supports_effort = cache_capabilities.supports_effort_updates
    monkeypatch.setattr(model_adapter, "counting_shape", lambda spec: WireShape.OPENAI_RESPONSE
                        if spec.base_url == url else counting_shape(spec))
    monkeypatch.setattr(model_adapter, "supports_native_compaction", lambda spec:
                        spec.base_url == url or supports_compact(spec))
    def local_effort(shape, model, base_url, capabilities):
        return supports_effort(shape, model, "https://api.openai.com/v1" if base_url == url else base_url, capabilities)
    monkeypatch.setattr(cache_capabilities, "supports_effort_updates", local_effort)
    monkeypatch.setattr(effort_updates, "supports_effort_updates", local_effort)
    # An independent compatibility transport captures exactly what the old
    # Python program would send while the native route uses real loopback I/O.
    legacy_settings, native_settings = Settings("endpoint"), Settings("endpoint")
    class Legacy(OperationTransport):
        def frames(self, endpoint, request):
            self.requests.append(request)
            if dynamic_policy and request.operation == "compact":
                legacy_settings.set_think_level("endpoint", "low")
            yield _JSONFrame(0, compact_value if request.operation == "compact" else {"input_tokens": 41})

    if authored_hook:
        from pal.llm.model_hooks import ModelHook, ModelHookRegistry
        if authored_hook == "subclass":
            class CustomHook(ModelHook):
                def apply(self, request):
                    at = next((i for i, message in enumerate(request.messages)
                               if message.role not in {MessageRole.SYSTEM, MessageRole.DEVELOPER}), len(request.messages))
                    extra = LLMMessageIR(MessageRole.DEVELOPER, (TextPartIR(f"Custom adapter {len(request.messages)}"),))
                    return replace(request, messages=(*request.messages[:at], extra, *request.messages[at:]))
            hook = CustomHook(ep.model_id)
        else:
            hook = ModelHook(ep.model_id, developer_instructions=("Authored adapter instruction",))
        hooks = ModelHookRegistry({ep.model_id: hook})
        def load_oracle_hooks(cls, runtime_root, *, native_only=False):
            assert not native_only, "authored Python hook fixture is portable-only"
            return hooks
        monkeypatch.setattr(ModelHookRegistry, "load", classmethod(load_oracle_hooks))
    legacy_transport = Legacy()
    legacy = LLMRuntime(EndpointResolver(endpoints=(ep,)), legacy_settings,
                        endpoint_invoker=ShapeEndpointInvoker(transport=legacy_transport))
    host = NativeModelHost(native_module)
    attempts = []
    invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=lambda _: "offline"),
        native_model_host=host, native_model_auto=frozen, native_projection_bridge=NativeProjectionBridge(host, direct=True))
    runtime = LLMRuntime(EndpointResolver(endpoints=(ep,)), native_settings, endpoint_invoker=invoker)
    invoker.configure_attempt_sink(attempts.append)
    if dynamic_policy:
        from pal.llm.native_model_service import NativeAuxKind
        auxiliary = invoker.native_auxiliary_program
        def refresh_after_compact(*args, **kwargs):
            result = yield from auxiliary(*args, **kwargs)
            if kwargs["kind"] is NativeAuxKind.COMPACT:
                native_settings.set_think_level("endpoint", "low")
            return result
        monkeypatch.setattr(invoker, "native_auxiliary_program", refresh_after_compact)
    try:
        base = request()
        system, developer = (replace(m, prompt_region=PromptRegionIR.STABLE_SYSTEM) for m in base.messages[:2])
        dated = replace(developer, parts=(TextPartIR(developer.text + "\n\nUTC context date: 𝟐０٢६-１１-٢٨"),))
        user = replace(base.messages[2], prompt_region=PromptRegionIR.SETTLED_HISTORY,
            metadata={"pal_effort_update": {"endpoint_id": "endpoint", "model_id": ep.model_id,
                "wire_shape": WireShape.OPENAI_RESPONSE.value, "route_origin": native_origin(ep), "effort": "low"}})
        answer = replace(base.messages[3], prompt_region=PromptRegionIR.SETTLED_HISTORY)
        src = replace(base, messages=(system, dated, user, answer), logical_scope_id="compact",
                      policy=replace(base.policy, thinking_level=ThinkingLevel.HIGH), request_instructions="" if frozen else "temporary")
        fresh = replace(base.messages[4], prompt_region=PromptRegionIR.ACTIVE_INPUT,
                        metadata={"conversation_origin": "fixture"} if frozen else {})
        pending = replace(src, messages=(system, developer, fresh))
        if dynamic_policy:
            pending = replace(pending, policy=replace(pending.policy, thinking_level=None))
        if not with_pending:
            pending = None
        expected = asyncio.run(legacy.acompact_native(src, next_request=pending))
        expected_wire = [(f"/v1/responses/{r.operation}", thaw_json(r.payload)) for r in legacy_transport.requests]
        # The frozen Python transport predates native compact cache affinity.
        # Compare every wire field, including the key derived by the generation
        # policy. This fixture explicitly disables caching in the frozen case.
        if not frozen:
            from pal.llm.prompt_cache import _cache_key
            context = ShapeContext(WireShape.OPENAI_RESPONSE, "endpoint", ep.model_id)
            for path, payload in expected_wire:
                if path == "/v1/responses/compact":
                    payload["prompt_cache_key"] = _cache_key(src, context)
        caplog.clear()
        effects = []
        original_execute = NativePull.execute
        async def observed(effect):
            effects.append(effect)
            await original_execute(effect)
        def forbidden(*args, **kwargs):
            pytest.fail("direct native Compact entered Python wire/worker path")
        monkeypatch.setattr(NativePull, "execute", observed)
        monkeypatch.setattr(invoker, "encode_request", forbidden)
        monkeypatch.setattr(invoker, "encode_compact_request", forbidden)
        monkeypatch.setattr(invoker, "invoke_operation", forbidden)
        monkeypatch.setattr(runtime, "_count_native_input_legacy", forbidden)
        archive_worker = asyncio.to_thread
        monkeypatch.setattr(asyncio, "to_thread", forbidden)
        if frozen:
            from pal.llm.history_projection import HistoryProjection
            from pal.llm.ir import NativeRightMessages
            from pal.llm.serde import message_to_payload
            from pal.memory.history_owner import native_history_owner_factory
            from pal.memory.native_submission import NativeFrozenSource
            from pal.memory.native_turn_storage import native_turn_table_factory
            from pal.memory.service import InMemoryL1Store, MemoryService
            from pal.memory.turn_ir import L1TurnIR, L1TurnState, L1TurnStore
            if not getattr(native_module, "HISTORY_FROZEN_COMPACT_INPUT_ENABLED", False):
                pytest.skip("frozen native compact input required")
            memory = MemoryService(l2_store=None, l1_store=InMemoryL1Store(L1TurnStore(table_factory=native_turn_table_factory(native_module))),
                                   history_owner_factory=native_history_owner_factory(native_module))
            hidden = replace(user, message_id="excluded")
            memory.history_root.store.append(L1TurnIR("L", (user, hidden, answer), L1TurnState.SETTLED,
                metadata={"prompt_context_state": {"stable": [message_to_payload(system), message_to_payload(dated)],
                                                   "excluded": [hidden.message_id]}}))
            memory.history_root.promote()
            cut = memory.begin_left_compaction("frozen", reason="test")
            memory.history_root.begin_right_turn("R", user_message=pending.messages[-1])
            has_successor = getattr(native_module, "HISTORY_COMPACT_SUCCESSOR_ENABLED", False)
            if has_successor:
                monkeypatch.setattr(memory.history_root, "right_turns", forbidden)
                monkeypatch.setattr(memory.history_root.store._records, "get", forbidden)
            monkeypatch.setattr(NativeFrozenSource, "materialize", forbidden)
            projection = HistoryProjection(None, [], lambda messages, **_: messages,
                lambda ep: runtime.metadata(preferred_endpoint_id=ep).to_payload(), native_settled_projection=True)
            source = projection.prepare_compaction_source(memory, runtime, cut, logical_scope_id="compact",
                preferred_endpoint_id="endpoint", preferred_model_id=ep.model_id, active_turn_id="R",
                strategy="openai_responses", build_request=lambda *_: pending)
            assert isinstance(source.replay_request.messages, NativeRightMessages)
            src = source.replay_request
            pending = source.next_request
            if has_successor:
                assert isinstance(pending.messages, NativeRightMessages) and not pending.messages.materialized
            src = replace(src, metadata={"compaction_op_id": "frozen", "compaction_strategy": "openai_responses",
                                         "retained_result_call_ids": []})
            assert runtime._native_direct_for(ep, src)
            monkeypatch.setattr(NativeRightMessages, "_materialize", forbidden)
        openings = []
        native_successors = []
        reuse_expected = host.reuses_compact_successor and not authored_hook and not dynamic_policy
        with monkeypatch.context() as during_count:
            if reuse_expected:
                compile_request = runtime._compile_request_program
                compile_calls = []
                def observe_compile(*args, **kwargs):
                    compile_calls.append(1)
                    assert len(compile_calls) <= (2 if with_pending else 1)
                    return compile_request(*args, **kwargs)
                during_count.setattr(runtime, "_compile_request_program", observe_compile)
                open_successor = host.open_owned_successor
                def observe_successor(attempt, context, config, **kwargs):
                    native_successors.append(attempt)
                    assert not context.limits.verify
                    if host.retains_boundary_profile and context.scope:
                        assert isinstance(context.boundary, tuple) and len(context.boundary) == 2
                    return open_successor(attempt, context, config, **kwargs)
                during_count.setattr(host, "open_owned_successor", observe_successor)
            elif host.reuses_compact_successor:
                during_count.setattr(host, "open_owned_successor", forbidden)
            if host.compact_admission is not None:
                from pal.llm.request_contracts import PreparedLLMRequest
                during_count.setattr(PreparedLLMRequest, "compact_required", property(forbidden))
            if host.compile_policy is not None:
                from pal.llm.native_model_service import RequestPolicyCode
                original_policy = host.compile_policy
                decisions = []
                def observe_policy(value):
                    result = original_policy(value)
                    decisions.append(result[0])
                    return result
                during_count.setattr(host, "compile_policy", observe_policy)
            if host.retains_policy:
                encode_method = "_encode_budget_surface" if host.retains_budget_surface else "_encode_right"
                original_encode = host._encode_budget_surface if host.retains_budget_surface else host._encode_right
                retained_inputs = []
                def observe_envelope(value, *args):
                    encoded, right, tools = original_encode(value, *args)
                    if value.policy.native_policy_pin is not None:
                        assert isinstance(encoded, tuple) and len(encoded) in (3, 8)
                        assert encoded[2] is value.policy.native_policy_pin
                        if len(encoded) == 8:
                            assert host.retains_budget_surface
                            assert encoded[3:] == (value.policy.temperature, value.policy.tool_choice,
                                                   value.model_hint, value.logical_scope_id, value.request_instructions)
                            assert not encoded[0] or isinstance(json.loads(encoded[0]), list)
                        else:
                            assert set(json.loads(encoded[0])["policy"]) == {"temperature", "tool_choice"}
                        retained_inputs.append(value.policy.native_policy_pin)
                    return encoded, right, tools
                during_count.setattr(host, encode_method, observe_envelope)
            if hasattr(native_module, "select_compact_prefix"):
                from pal.llm import compaction
                from pal.llm.native_model_service import NativeCompactionEvidence
                during_count.setattr(compaction, "compact_covered_preamble", forbidden)
                during_count.setattr(NativeCompactionEvidence, "covered_prefix", property(forbidden))
            if host.retains_aux_input:
                from pal.llm.native_model_service import NativeAuxKind, NativeCountMode, NativeModelError, SubmissionExtent
                prepare = host.prepare_auxiliary
                def observe_opening(endpoint, request, **kwargs):
                    seed = kwargs["measured_input"]
                    assert seed.source() is request and seed.endpoint == endpoint
                    openings.append((seed, kwargs["kind"], kwargs["mode"]))
                    if len(openings) == 1:
                        for wrong_endpoint, other in ((endpoint, replace(request)), ("other", request)):
                            with pytest.raises(NativeModelError) as rejected:
                                prepare(wrong_endpoint, other, **kwargs)
                            assert rejected.value.failure.extent is SubmissionExtent.NOT_SUBMITTED
                        assert not seen
                    return prepare(endpoint, request, **kwargs)
                during_count.setattr(host, "_request", forbidden)
                during_count.setattr(host, "prepare_auxiliary", observe_opening)
            if (frozen and hasattr(native_module, "insert_pinned_compact_seed")) or getattr(native_module, "MODEL_COMPACT_SLOTS_ENABLED", False):
                from pal.llm.ir import NativeCompactOutput, NativeCompactPayload
                during_count.setattr(NativeCompactOutput, "materialize", forbidden)
                if getattr(native_module, "HISTORY_COMPACT_PREFIX_ENABLED", False):
                    from pal.llm.ir import NativeCompactPrefix
                    during_count.setattr(NativeCompactPrefix, "materialize", forbidden)
            sealed_inputs = []
            with monkeypatch.context() as compact_owner:
                if host.seals_compact_marker:
                    from pal.llm.ir import NativeSealedCompactMarker
                    from pal.llm.native_model_service import NativeCompactionEvidence
                    compact_owner.setattr(NativeCompactionEvidence, "select_prefix", forbidden)
                    compact_owner.setattr(NativeSealedCompactMarker, "_read_fields", forbidden)
                    if host.owns_compact_replay:
                        compact_owner.setattr(host, "seal_compact_marker", forbidden)
                        compact_owner.setattr(host, "bound_compact_marker", forbidden)
                        wrap = host.compact_marker_from_pin
                        def observe_wrap(*args, **kwargs):
                            marker = wrap(*args, **kwargs)
                            if not sealed_inputs:
                                sealed_inputs.append(marker)
                            return marker
                        compact_owner.setattr(host, "compact_marker_from_pin", observe_wrap)
                    else:
                        seal = host.seal_compact_marker
                        def observe_seal(*args, **kwargs):
                            before = seal(*args, **kwargs)
                            sealed_inputs.append(before)
                            return before
                        compact_owner.setattr(host, "seal_compact_marker", observe_seal)
                if host.owns_compact:
                    compact_owner.setattr(host, "compact_admission", forbidden)
                    compact_owner.setattr(runtime, "_count_native_program", forbidden)
                    if host.prepares_compact:
                        compact_owner.setattr(host, "begin_compact", forbidden)
                    if host.owns_compact_submit:
                        from pal.llm.native_model_service import CompactControl
                        if host.owns_compact_replay:
                            compact_owner.setattr(host, "control_compact", forbidden)
                        else:
                            control = host.control_compact
                            def binding_only(attempt, action, **kwargs):
                                assert action is CompactControl.COMPLETE_BINDING
                                return control(attempt, action, **kwargs)
                            compact_owner.setattr(host, "control_compact", binding_only)
                        compact_owner.setattr(host, "finish_compact", forbidden)
                actual = asyncio.run(runtime.acompact_native(src, next_request=pending))
            if host.seals_compact_marker:
                marker = actual[0].payload.marker
                assert isinstance(marker, NativeSealedCompactMarker)
                assert marker._fields is None and marker._prefix is None
                assert len(sealed_inputs) == 1 and sealed_inputs[0]._fields is None
                if reuse_expected:
                    assert sealed_inputs[0] is marker and len(native_successors) == 1
                    assert len(compile_calls) == (2 if with_pending else 1)
                else:
                    assert "input_token_upper_bound" not in sealed_inputs[0]
                assert marker["input_token_upper_bound"] == 41
                from pal.llm.native_model_service import NativeModelError
                with pytest.raises(NativeModelError):
                    host.bound_compact_marker(marker, 42)
                from pal.llm.compaction import validate_native_window
                with pytest.raises(ValueError, match="invalid native compaction window"):
                    validate_native_window(replace(actual[0], endpoint_id="wrong-route"))
            expected_preparations = (2 if with_pending else 1) if reuse_expected else (3 if with_pending else 2)
            if host.compile_policy is not None:
                assert decisions.count(RequestPolicyCode.OK) == expected_preparations
            if host.retains_policy:
                assert len(retained_inputs) >= expected_preparations
            if not frozen and getattr(native_module, "MODEL_COMPACT_SLOTS_ENABLED", False):
                from pal.llm.native_model_service import BudgetCode, FailureKind, SubmissionExtent
                replay = actual[0]
                first = LLMMessageIR(MessageRole.ASSISTANT, replay=replay, semantic_kind="conversation_continuity")
                second = replace(first, message_id="another-seed")
                authored = replace(src, messages=(first, user, second))
                budget = host._budget_value("endpoint", "", "", authored)
                body, slots = budget[5]
                assert [(i, key) for i, key, _ in slots] == [(0, first.message_id), (2, second.message_id)]
                assert "encrypted_content" not in body
                rows = json.loads(body)["messages"]
                shell = rows[0]["replay"]["payload"][NATIVE_WINDOW_KEY]
                if host.seals_compact_marker:
                    assert shell == {}
                else:
                    assert shell["covered_prefix"] == []
                def measure(value):
                    return host._binding.measure_budget((*budget[:5], value, *budget[6:]))
                for invalid in ((slots[0], slots[0]), slots[::-1], ((3, first.message_id, slots[0][2]),),
                                ((0, second.message_id, slots[0][2]),)):
                    assert measure((body, invalid))[0] == BudgetCode.SCHEMA
                with pytest.raises(TypeError):
                    measure((body, ((0, first.message_id, object()),)))
                assert measure((body, slots))[0] == BudgetCode.OK
                if host.seals_compact_marker:
                    changed = json.loads(body)
                    changed["messages"][0]["replay"]["endpoint_id"] = "wrong-route"
                    assert measure((json.dumps(changed), slots))[0] == BudgetCode.SCHEMA
                if host.retains_budget_surface and host.retains_policy:
                    from pal.llm.endpoint_spec import LLMEndpointSpec
                    effective = runtime._compile_native_generation_policy(
                        LLMEndpointSpec.from_value(ep), authored.policy, authored, host.compile_policy, check_replay=False)
                    typed_request = replace(authored, policy=effective)
                    typed = host._budget_value("endpoint", "", "", typed_request, typed_surface=True)
                    envelope = typed[5]
                    assert len(envelope) == 8 and envelope[2] is effective.native_policy_pin
                    assert json.loads(envelope[0]) == rows and envelope[1] == slots
                    encoded_legacy = host._budget_value("endpoint", "", "", typed_request)
                    assert host._binding.measure_budget(typed) == host._binding.measure_budget(encoded_legacy)
                    for invalid in ((slots[0], slots[0]), slots[::-1], ((3, first.message_id, slots[0][2]),)):
                        assert host._binding.measure_budget((*typed[:5], (envelope[0], invalid, *envelope[2:]), *typed[6:]))[0] == BudgetCode.SCHEMA
                    assert host._binding.measure_budget((*typed[:5], ("", *envelope[1:]), *typed[6:]))[0] == BudgetCode.SCHEMA
                    changed = json.loads(body)
                    changed["messages"][0]["replay"]["payload"][NATIVE_WINDOW_KEY]["version"] = 1
                    assert measure((json.dumps(changed), slots))[0] == BudgetCode.SCHEMA
                bare_request = ("endpoint", (body, slots[::-1]), 3000)
                for code, failure in (host._binding.count(bare_request),
                                      host._binding.compact((bare_request, 2000)),
                                      host._binding.prepare_aux((bare_request, 0, 0, 0, None, False, None)),
                                      host._binding.generate((bare_request, "answer", False, "", None, False, None))):
                    assert code == 1 and failure[:2] == (FailureKind.INVALID_REQUEST, SubmissionExtent.NOT_SUBMITTED)
            if host.retains_aux_input:
                source, kind, mode = openings[0]
                assert (kind, mode) == (NativeAuxKind.COUNT, NativeCountMode.COMPACT_SOURCE)
                assert [kind for seed, kind, _ in openings if seed is source] == [
                    NativeAuxKind.COUNT, NativeAuxKind.DESCRIBE_COMPACT, NativeAuxKind.COMPACT]
                if reuse_expected:
                    assert openings[-1][0] is source and openings[-1][1:] == (NativeAuxKind.COMPACT, NativeCountMode.GENERATION)
                else:
                    assert openings[-1][0] is not source and openings[-1][1:] == (NativeAuxKind.COUNT, NativeCountMode.GENERATION)
            if frozen and hasattr(native_module, "insert_pinned_compact_seed"):
                assert type(actual[0].payload) is NativeCompactPayload
                assert actual[0].payload.body._items is None
                assert actual[0].payload[NATIVE_WINDOW_KEY]["version"] == 1
                from pal.llm.compaction import validate_native_window
                from pal.memory.native_turn_storage import TableCode
                replay = actual[0]
                invalid = replace(replay, payload=NativeCompactPayload(replay.payload.body, {"version": 0}))
                with pytest.raises(ValueError, match="invalid native compaction window"):
                    validate_native_window(invalid)
                table = memory.history_root.store._records._native
                result, successor = table.project_compact_successor(cut.native_span._pin, "[]")
                assert result[0] == TableCode.OK
                duplicate = replace(replay, payload={"output": [], NATIVE_WINDOW_KEY: expected[0].payload[NATIVE_WINDOW_KEY]})
                message = LLMMessageIR(MessageRole.ASSISTANT, replay=duplicate, semantic_kind="conversation_continuity")
                rejected = native_module.insert_pinned_compact_seed(successor, json.dumps(message_to_payload(message)),
                                                                   replay.payload.body.pin.handle)
                assert rejected[0] == TableCode.SCHEMA
                if getattr(native_module, "HISTORY_COMPACT_PREFIX_ENABLED", False):
                    fields, pins = replay.payload.seed_fields(prefix_pins=True)
                    if host.seals_compact_marker:
                        assert fields == {}
                    else:
                        assert fields["covered_prefix"] == ()
                    slot_error = "marker slot" if host.seals_compact_marker else "prefix slot"
                    def shell_with_prefix(value):
                        bad_marker = {**fields, "covered_prefix": value}
                        bad_replay = replace(replay, payload={NATIVE_WINDOW_KEY: bad_marker})
                        return message_to_payload(replace(message, replay=bad_replay))
                    bad_slot = shell_with_prefix([{"role": "system"}])
                    rejected = native_module.insert_pinned_compact_seed(successor, json.dumps(bad_slot), pins)
                    assert rejected[0] == TableCode.SCHEMA and slot_error in rejected[1]
                    with pytest.raises(TypeError):
                        native_module.insert_pinned_compact_seed(successor, json.dumps(bad_slot), pins[::-1])
                    if host.seals_compact_marker:
                        wrong = message_to_payload(replace(message, replay=replace(replay, endpoint_id="wrong",
                            payload={NATIVE_WINDOW_KEY: {}})))
                        rejected = native_module.insert_pinned_compact_seed(successor, json.dumps(wrong), pins)
                        assert rejected[0] == TableCode.SCHEMA and "route" in rejected[1]
                if hasattr(table, "prepare_pinned_compact_install"):
                    from pal.llm.compaction_engine import CompactionClockKind, CompactionEngine
                    from pal.llm.resident_compaction import PalCompactionPolicy
                    from pal.memory.compaction_candidate import CompactionCandidate
                    from pal.memory.persistence.conversation import ConversationHistoryReference

                    class CompletedModel:
                        async def acompact_native(self, *_args, **_kwargs):
                            return actual

                    staged = []
                    archive = ConversationHistoryReference(None, (), {"compact_op_id": "frozen",
                        "conversation_id": "session", "source_stamp": cut.stamp, "timezone": "UTC"}, (), staged.append)
                    snapshot = memory.capture_compaction(cut, target_input_budget=2048, reserved_output_tokens=128,
                        clock_kind=CompactionClockKind.USER_TURN, clock_value=1, replay_request=src, next_request=pending,
                        metadata={"compaction_strategy": "openai_responses"})
                    malformed = {"turn_id": "compact-summary", "state": "settled", "revision": 0, "metadata": {},
                                 "messages": [message_to_payload(message)]}
                    proof = cut.native_span
                    refused = table.prepare_pinned_compact_install(proof._pin, proof.whole, proof.intra, proof.stamp,
                                                                  json.dumps(malformed), False, replay.payload.body.pin.handle)
                    assert refused[0] == TableCode.SCHEMA and not refused[2]
                    if getattr(native_module, "HISTORY_COMPACT_PREFIX_ENABLED", False):
                        refused = table.prepare_pinned_compact_install(proof._pin, proof.whole, proof.intra, proof.stamp,
                            json.dumps({**malformed, "messages": [bad_slot]}), False, pins)
                        assert refused[0] == TableCode.SCHEMA and not refused[2] and slot_error in refused[1]
                    during_count.setattr(CompactionCandidate, "as_entry", forbidden)
                    decision = asyncio.run(CompactionEngine(PalCompactionPolicy()).run(snapshot, llm_runtime=CompletedModel(),
                                                                                      commit_hooks=archive))
                    assert decision.status == "candidate" and decision.summary_entry is None
                    during_count.setattr(asyncio, "to_thread", archive_worker)  # The archive stage owns its worker.
                    with monkeypatch.context() as installing:
                        if host.seals_compact_marker:
                            installing.setattr(NativeSealedCompactMarker, "_read_fields", forbidden)
                        installed = asyncio.run(memory.install_compaction(snapshot, summary_entry=decision.candidate, commit_hooks=archive))
                    assert installed.metadata["status"] == "committed" and installed.projected_entries == []
                    assert staged[0]["operation_id"] == "frozen"
                    code, _, token = table.lookup("compact-summary")
                    assert code == TableCode.OK
                    code, _, raw = table.read("compact-summary", token)
                    assert code == TableCode.OK
                    seed = json.loads(raw)["messages"][0]
                    assert seed["replay"]["payload"]["output"] == compact_output
                    assert seed["replay"]["payload"][NATIVE_WINDOW_KEY] == thaw_json(expected[0].payload[NATIVE_WINDOW_KEY])
                    assert seed["metadata"]["conversation_history"]["conversation_id"] == "session"
                    assert actual[0].payload.body._items is None
        if frozen and hasattr(native_module, "insert_pinned_compact_seed"):
            from pal.memory.compaction_candidate import CompactionCandidate
            stored = CompactionCandidate(native_window=actual[0]).as_entry().payload["native_window"]["payload"]
            assert list(stored) == ["output", NATIVE_WINDOW_KEY] and stored["output"] == compact_output
            stored["output"].clear()
        assert actual == expected
        assert seen == expected_wire
        assert effects
        replay, tokens, usage = actual
        assert tokens == 41 and usage == compact_value["usage"]
        marker = replay.payload[NATIVE_WINDOW_KEY]
        assert marker["pal_effort_pin"]["effective"] == "low"
        assert marker["covered_prefix"][1]["content"][0]["text"] == (developer.text if with_pending and authored_hook != "subclass" else dated.text)
        assert thaw_json(replay.payload["output"]) == compact_output
        assert not LLMMessageIR(MessageRole.ASSISTANT, replay=replay).tool_calls
        assert len(attempts) == 1 and attempts[0].status == "success" and attempts[0].usage.input_tokens == 80
        assert attempts[0].provider_generation_id == "cmp_fixture"
        logs = [json.loads(r.message.split(" ", 1)[1]) for r in caplog.records
                if r.message.startswith("llm_input_transformations ")]
        assert len(logs) == 1 and logs[0]["input_transformations"] == transforms
        assert logs[0]["output_reasoning_ids"] == ["r2"]
        assert "opaque-secret" not in repr(logs)
    finally:
        legacy.close()
        runtime.close()
        server.shutdown()
        server.server_close()
        thread.join(timeout=2)


@pytest.mark.parametrize("mode", ["full", "split"])
def test_standalone_native_compaction_evidence_and_window(mode):
    from pal.llm.ir import LLMMessageIR, MessageRole, ReplayEnvelope, ThinkingLevel

    root = os.environ.get("PAL_NATIVE_MODEL_BUILD")
    if not root:
        pytest.skip("native model build not supplied")
    build = Path(root).resolve()
    driver = build / "native_model_auxiliary_driver"
    if not driver.is_file():
        pytest.skip("native auxiliary driver not built")
    seen = []
    shape = WireShape.OPENAI_RESPONSE
    origin = "d" * 64
    ctx = ShapeContext(shape, "endpoint", "gpt-6.2-sol", base_url="https://api.openai.com/v1", route_origin=origin)
    options = {"count_input": True, "compact": True, "native_origin": origin, "effort_updates": True,
               "thinking_levels": ["low", "high"], "sampling_policy": "unsupported"}
    base = request()
    preamble = tuple(replace(m, prompt_region=PromptRegionIR.STABLE_SYSTEM) for m in base.messages[:2])
    prefix = codec_for_shape(shape).encode(replace(base, messages=preamble), ctx).payload["input"]
    opaque = [{"type": "compaction", "encrypted_content": "old", "future": {"exact": True}},
              {"type": "configuration_update", "reasoning": {"effort": "low"}}]
    window = LLMMessageIR(MessageRole.ASSISTANT, (), message_id="window", semantic_kind="conversation_continuity",
        replay=ReplayEnvelope(shape, "endpoint", ctx.model_id, {"output": opaque, "_pal_compaction": {
            "version": 1, "origin": origin, "covered_prefix": prefix}}))
    req = replace(base, messages=(*preamble, window, base.messages[-1]),
                  policy=replace(base.policy, thinking_level=ThinkingLevel.HIGH))
    reference = codec_for_shape(shape).encode(req, ctx).payload

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            seen.append((self.path, json.loads(self.rfile.read(int(self.headers["Content-Length"])))))
            payload = ({"output": [{"type": "compaction", "encrypted_content": "new"}]} if self.path.endswith("/compact")
                       else {"input_tokens": 17 if len(seen) == 1 else 9})
            raw = json.dumps(payload).encode()
            self.send_response(200)
            self.send_header("Content-Length", str(len(raw)))
            self.send_header("Content-Type", "application/json")
            self.end_headers()
            self.wfile.write(raw)

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        proc = subprocess.run([str(driver), str(build / "pal_model_openai_response.so"), shape.value,
            f"http://127.0.0.1:{server.server_port}/v1", mode, ctx.model_id, json.dumps(options)],
            input=json.dumps(request_to_payload(req), ensure_ascii=False), text=True, capture_output=True, timeout=15)
        assert proc.returncode == 0, proc.stderr
        result = json.loads(proc.stdout)
        assert result["covered_prefix"] == prefix and result["effective_effort"] == "low"
        assert result["count"] == 17 and result["compact_count"] == 9 and result["submitted"] == 3
        assert seen[0][1] == count_payload(shape, reference)
        compact = {"model": ctx.model_id, "input": [i for i in reference["input"] if i.get("type") != "configuration_update"]}
        assert [r[1] for r in seen[1:]] == [compact, compact]
    finally:
        server.shutdown()
        server.server_close()
        thread.join(timeout=2)


@pytest.mark.parametrize("case", ["premium_provider_failure", "premium_refused_prepare", "tail_above_tier", "tier_count_failure", "cancel_count", "cancel_compact", "prepare_receipt_failure"])
def test_runtime_direct_compact_premium_requires_submission(native_module, monkeypatch, case):
    import asyncio
    import pal.llm.runtime as runtime_module
    from pal.llm import model_adapter
    from pal.llm.compaction import PremiumCompactionError
    from pal.llm.endpoint import ShapeEndpointInvoker
    from pal.llm.native_model_invocation import NativeProjectionBridge
    from pal.llm.native_model_service import NativeModelError, NativeModelHost, SubmissionExtent
    from pal.llm.runtime import EndpointResolver, LLMRequestPreparationError, LLMRuntime
    from pal.llm.transport import DirectEndpointTransport
    from tests.test_model_switch import endpoint, Settings

    if not getattr(native_module, "MODEL_SERVICE_ENABLED", False):
        pytest.skip("model-enabled native extension required")
    seen = []
    release = threading.Event()

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_POST(self):
            seen.append(self.path)
            self.rfile.read(int(self.headers["Content-Length"]))
            compact = self.path.endswith("/compact")
            if (case == "cancel_count" and not compact) or (case == "cancel_compact" and compact):
                release.wait(5)
            failed = compact or case == "tier_count_failure"
            raw = b'{"error":{"message":"provider rejected"}}' if failed else b'{"input_tokens":41}'
            self.send_response(400 if failed else 200)
            self.send_header("Content-Length", str(len(raw)))
            self.send_header("Content-Type", "application/json")
            self.end_headers()
            try:
                self.wfile.write(raw)
            except (BrokenPipeError, ConnectionResetError):
                pass

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    url = f"http://127.0.0.1:{server.server_port}/v1"
    capabilities = {"prompt_cache": {"mode": "explicit"}} if case == "premium_refused_prepare" else {}
    ep = endpoint("endpoint", "gpt-6.2-sol", base_url=url, transport="http", capabilities_blob=capabilities,
                  thinking_levels_blob=["off"], default_thinking_level="off")
    monkeypatch.setattr(model_adapter, "counting_shape", lambda spec: WireShape.OPENAI_RESPONSE)
    monkeypatch.setattr(model_adapter, "supports_native_compaction", lambda spec: True)
    monkeypatch.setattr(runtime_module, "standard_input_limit", lambda spec: 30)
    host = NativeModelHost(native_module)
    invoker = ShapeEndpointInvoker(transport=DirectEndpointTransport(credential_resolver=lambda _: "offline"),
        native_model_host=host, native_projection_bridge=NativeProjectionBridge(host, direct=True))
    runtime = LLMRuntime(EndpointResolver(endpoints=(ep,)), Settings("endpoint"), endpoint_invoker=invoker)
    if case == "premium_refused_prepare":
        monkeypatch.setattr(host, "supports_compact_cache_markers", False)
    req = request()
    if case == "tail_above_tier":
        req = replace(req, metadata={"compact_includes_right_tail": True})
    def forbidden(*args, **kwargs):
        pytest.fail("direct compact used compatibility path")
    monkeypatch.setattr(invoker, "invoke_operation", forbidden)
    monkeypatch.setattr(asyncio, "to_thread", forbidden)
    try:
        if case in {"cancel_count", "cancel_compact", "prepare_receipt_failure"}:
            if not host.owns_compact:
                pytest.skip("image predates owner-side compact counts")
            from pal.llm.native_model_service import CompactAction, CompactControl
            attempts = []
            finished = []
            begin, finish = host.begin_compact, host.finish_compact
            def track_begin(*args, **kwargs):
                attempt = begin(*args, **kwargs)
                attempts.append(attempt)
                return attempt
            def track_finish(attempt, possible):
                result = finish(attempt, possible)
                finished.append(attempt)
                return result
            if host.prepares_compact:
                measure = host.measure_budget
                def track_prepare(*args, **kwargs):
                    preparation = kwargs.get("compact_preparation")
                    if preparation is not None:
                        def track_started(attempt):
                            attempts.append(attempt)
                            preparation.started(attempt)
                        kwargs["compact_preparation"] = replace(preparation, started=track_started)
                    return measure(*args, **kwargs)
                monkeypatch.setattr(host, "measure_budget", track_prepare)
                monkeypatch.setattr(host, "begin_compact", forbidden)
            else:
                monkeypatch.setattr(host, "begin_compact", track_begin)
            monkeypatch.setattr(host, "finish_compact", track_finish)

            if case == "prepare_receipt_failure":
                if not host.prepares_compact:
                    pytest.skip("image predates combined compact preparation")
                from pal.llm.native_model_service import BudgetCode, NativeBudgetError
                receipt = host._budget_receipt
                def fail_after_start(*args, **kwargs):
                    if attempts:
                        raise NativeBudgetError(BudgetCode.INVALID, "injected receipt failure")
                    return receipt(*args, **kwargs)
                monkeypatch.setattr(host, "_budget_receipt", fail_after_start)
                with pytest.raises(NativeBudgetError) as refused:
                    asyncio.run(runtime.acompact_native(req))
                assert refused.value.diagnostic == "injected receipt failure"
                assert not seen
                assert attempts == finished and len(attempts) == 1
                assert host.control_compact(attempts[0], CompactControl.DESCRIBED)[0] == CompactAction.REFUSED
                return

            async def cancelled():
                task = asyncio.create_task(runtime.acompact_native(req))
                path = "/v1/responses/compact" if case == "cancel_compact" else "/v1/responses/input_tokens"
                try:
                    async with asyncio.timeout(3):
                        while path not in seen:
                            await asyncio.sleep(.001)
                    task.cancel()
                    with pytest.raises(asyncio.CancelledError):
                        await task
                finally:
                    release.set()
                    if not task.done():
                        task.cancel()
                        await asyncio.gather(task, return_exceptions=True)
            asyncio.run(cancelled())
            assert attempts == finished and len(attempts) == 1
            assert host.control_compact(attempts[0], CompactControl.DESCRIBED)[0] == CompactAction.REFUSED
            return
        if case == "tier_count_failure":
            from pal.llm.transport_contracts import LLMHTTPTransportError
            with pytest.raises(LLMHTTPTransportError) as refused:
                asyncio.run(runtime.native_source_over_standard_limit(req))
            assert refused.value.status == 400
            native = refused.value.__cause__
            assert isinstance(native, NativeModelError)
            assert native.failure.extent is not SubmissionExtent.NOT_SUBMITTED
            assert seen == ["/v1/responses/input_tokens"]
            return
        if host.retains_aux_input:
            monkeypatch.setattr(host, "_request", forbidden)
            with monkeypatch.context() as source_probe:
                if host.prices_compact_source:
                    source_probe.setattr(runtime, "_count_native_program", forbidden)
                assert asyncio.run(runtime.native_source_over_standard_limit(req))
            with monkeypatch.context() as at_limit:
                at_limit.setattr(runtime_module, "standard_input_limit", lambda spec: 41)
                assert not asyncio.run(runtime.native_source_over_standard_limit(req))
            assert seen == ["/v1/responses/input_tokens"]
        if case == "premium_provider_failure":
            with pytest.raises(PremiumCompactionError):
                asyncio.run(runtime.acompact_native(req))
            assert seen == ["/v1/responses/input_tokens", "/v1/responses/compact"]
        elif case == "premium_refused_prepare":
            with pytest.raises(NativeModelError) as failed:
                asyncio.run(runtime.acompact_native(req))
            assert failed.value.failure.extent is SubmissionExtent.NOT_SUBMITTED
            assert seen == ["/v1/responses/input_tokens"]
        else:
            with pytest.raises(LLMRequestPreparationError, match="standard input tier"):
                asyncio.run(runtime.acompact_native(req))
            assert seen == ["/v1/responses/input_tokens"]
    finally:
        release.set()
        runtime.close()
        server.shutdown()
        server.server_close()
        thread.join(timeout=2)
