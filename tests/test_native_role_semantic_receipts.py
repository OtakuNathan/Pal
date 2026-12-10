"""Passive semantic model response envelopes; no provider or tool execution."""
from __future__ import annotations

from copy import deepcopy

import pytest

from pal.bunshin.semantic_receipts import PortableSemanticReceiptGuard, bind_native_semantic_receipt_factory
from pal.llm.transport_contracts import LLMTransportError
from tests.test_native_live_bridge import native_module  # noqa: F401


def retry(identity="origin", index=0):
    return {"event": "semantic_retry", "attempt_id": identity, "index": index,
            "delay_ms": 500, "reason_code": 2, "usage": None}


def accepted(identity="origin-retry-1"):
    return {"event": "provider_started", "attempt_id": identity}


def attempt(identity="origin-retry-1"):
    return {"event": "semantic_attempt", "attempt_id": identity, "status": "success", "usage": {},
            "provider_generation_id": "", "returned_model": "", "actual_provider": "",
            "service_tier": "", "error_type": ""}


def update(sequence=0, *, terminal=False):
    return {"event": "semantic_update", "sequence": sequence, "delta_kind": "state" if terminal else "text",
            "response": {}}


def advice():
    return {"event": "semantic_preflight", "target_input_budget": 100, "reserved_output_tokens": 20, "response": {}}


@pytest.fixture(params=["portable", "native"])
def guard(request, native_module):
    factory = PortableSemanticReceiptGuard if request.param == "portable" else bind_native_semantic_receipt_factory(native_module)
    return factory("request")


def test_semantic_receipt_order_and_identity_are_exact(guard):
    with pytest.raises(LLMTransportError):
        guard.observe(update())
    first = retry()
    first["delay_ms"] = 499
    with pytest.raises(LLMTransportError):
        guard.observe(first)
    assert guard.observe(retry()) == ""
    with pytest.raises(LLMTransportError):
        guard.observe(advice())
    with pytest.raises(LLMTransportError, match="retry attempt identity changed"):
        guard.observe(retry("wrong", 1))
    with pytest.raises(LLMTransportError):
        guard.observe(accepted("wrong"))
    assert guard.observe(accepted()) == "origin-retry-1"
    with pytest.raises(LLMTransportError):
        guard.observe(accepted())
    with pytest.raises(LLMTransportError):
        guard.observe(attempt("wrong"))
    guard.observe(attempt())
    with pytest.raises(LLMTransportError):
        guard.observe(attempt())
    with pytest.raises(LLMTransportError):
        guard.observe(update(1))
    with pytest.raises(LLMTransportError, match="invalid semantic broker response"):
        guard.observe({**update(), "response": None})
    guard.observe(update())
    guard.observe(update(1, terminal=True))
    with pytest.raises(LLMTransportError):
        guard.observe(update(2))
    with pytest.raises(LLMTransportError):
        guard.finish(("wrong",))
    assert guard.finish(("origin-retry-1",))
    with pytest.raises(LLMTransportError):
        guard.finish(())


def test_semantic_compact_advice_has_no_acceptance(guard):
    with pytest.raises(LLMTransportError):
        guard.finish(())
    bad = advice()
    bad["reserved_output_tokens"] = True
    with pytest.raises(LLMTransportError):
        guard.observe(bad)
    guard.observe(advice())
    with pytest.raises(LLMTransportError):
        guard.observe(accepted())
    assert not guard.finish(())


def test_semantic_legacy_acceptance_uses_exact_request_id(guard):
    assert guard.observe({"event": "provider_started"}) == "request"
    guard.observe(update(terminal=True))
    assert not guard.finish(("legacy-attempt",))


def test_actual_selected_role_model_invoker_uses_native_receipt_owner(native_module, tmp_path, monkeypatch):
    from pal.bunshin.native_role_model_data import NativeRoleModelData
    from pal.bunshin.runner_components.runtime_build import build_role_llm
    from pal.bunshin.llm_semantic_proxy import _attempt_value
    from pal.core.runtime_config import RuntimeConfig
    from pal.foundation import PalV2Database
    from pal.llm.attempts import LLMAttemptResult
    from pal.llm.ir import GenerationPolicyIR, LLMMessageIR, LLMRequestIR, LLMResponseIR, LLMUsageIR, MessageRole, TextPartIR
    from pal.llm.models import LLMEndpointModel, PalRuntimeSettingModel
    from pal.llm.repository import LLMEndpointRepository, RuntimeSettingRepository
    from pal.llm.serde import response_to_payload
    from pal.shared import LLMFinishReason
    from tests.test_native_endpoint_catalog import fixture_endpoint

    db = PalV2Database(tmp_path / "model.sqlite")
    db.initialize([LLMEndpointModel, PalRuntimeSettingModel])
    runtime = None
    try:
        endpoint = fixture_endpoint(LLMEndpointRepository(), "text-fixture", supports_streaming=True)
        RuntimeSettingRepository().set_active_llm_endpoint_id(endpoint.endpoint_id)
        data = NativeRoleModelData(native_module, db.db_path)
        capture = data.capture()
        monkeypatch.setenv("PAL_BUNSHIN_NATIVE_MODEL_RPC", "1")
        runtime = build_role_llm(llm_authority="manager_proxy", runtime_root=tmp_path, run_id="fixture",
            llm_repository=data.endpoint_repository, settings=data.settings_repository,
            config=RuntimeConfig.defaults(), role_model_capture=capture, native_role_model=data)
        invoker = runtime.endpoint_invoker
        def forbidden(*args, **kwargs):
            pytest.fail("selected role entered legacy receipt guard or provider")
        monkeypatch.setattr(PortableSemanticReceiptGuard, "observe", forbidden)
        monkeypatch.setattr(invoker, "_client", forbidden)
        received = []
        submitted = []
        joined = []
        invoker.configure_attempt_sink(received.append)

        def message(text, ids=()):
            return response_to_payload(LLMResponseIR(
                LLMMessageIR(MessageRole.ASSISTANT, (TextPartIR(text),)), LLMFinishReason.STOP,
                attempt_ids=ids))
        physical = _attempt_value(LLMAttemptResult("origin-retry-1", endpoint.endpoint_id, endpoint.model_id,
                                                   endpoint.provider, "success", LLMUsageIR(raw_input_tokens=0, input_accounting="inclusive_cache")))
        frames = [retry(), accepted(), physical,
                  {**update(), "response": message("hello"), "text_delta": "hello", "tool_call": None},
                  {**update(1, terminal=True), "response": message("hello", ("origin-retry-1",)), "tool_call": None}]
        def local_frames(*args, **kwargs):
            try:
                yield from deepcopy(frames)
            finally:
                joined.append(True)
        monkeypatch.setattr(invoker, "_events", local_frames)
        request = LLMRequestIR((LLMMessageIR(MessageRole.USER, (TextPartIR("ordinary fixture"),)),), (), GenerationPolicyIR(30))
        updates = invoker.invoke_updates(capture.endpoints[0], request, submission_sink=submitted.append)
        first = next(updates)
        assert first.text_delta == "hello" and not joined
        final = next(updates)
        assert final.response.text == "hello" and joined
        with pytest.raises(StopIteration):
            next(updates)
        assert [item.attempt_id for item in received] == ["origin", "origin-retry-1"]
        assert [item.request_id for item in submitted] == ["origin-retry-1"]
        from pal.bunshin.semantic_receipts import PortableSemanticAuxiliaryGuard
        monkeypatch.setattr(PortableSemanticAuxiliaryGuard, "observe", forbidden)
        def local_count(*args, **kwargs):
            assert kwargs["operation"] == "input_tokens"
            try:
                yield {"event": "semantic_count", "input_tokens": 17}
            finally:
                joined.append(True)
        monkeypatch.setattr(invoker, "_events", local_count)
        assert invoker.count_request(capture.endpoints[0], request) == 17
        assert len(joined) == 2

    finally:
        if runtime is not None:
            runtime.close()
        db.close()


@pytest.fixture(params=["portable", "native"])
def auxiliary_factory(request, native_module):
    from pal.bunshin.semantic_receipts import PortableSemanticAuxiliaryGuard, bind_native_semantic_auxiliary_factory
    return (PortableSemanticAuxiliaryGuard if request.param == "portable"
            else bind_native_semantic_auxiliary_factory(native_module))


def test_auxiliary_count_requires_one_joined_receipt(auxiliary_factory):
    guard = auxiliary_factory("input_tokens", "endpoint", "model", "openai_response")
    with pytest.raises(LLMTransportError, match="omitted receipt"):
        guard.finish()
    assert not guard.observe({"event": "provider_started"})
    for value in (True, -1, 1.2):
        with pytest.raises(LLMTransportError, match="invalid semantic count receipt"):
            guard.observe({"event": "semantic_count", "input_tokens": value})
    assert guard.observe({"event": "semantic_count", "input_tokens": 2**90})
    with pytest.raises(LLMTransportError, match="duplicate"):
        guard.observe({"event": "semantic_count", "input_tokens": 1})
    guard.finish()
    with pytest.raises(LLMTransportError, match="omitted receipt"):
        guard.finish()


def test_auxiliary_preflight_advice_matches_model_and_scalar_breakdown(auxiliary_factory):
    guard = auxiliary_factory("preflight", "endpoint", "model", "openai_response")
    value = {"event": "semantic_preflight_advice", "advice": {
        "status": "ready", "active_model": "model", "fallback_chain": [],
        "target_input_budget": 0, "reserved_output_tokens": 10,
        "breakdown": {"count": 1, "flag": True, "source": "local", "none": None},
    }}
    for key, invalid in (("active_model", "other"), ("fallback_chain", ["other"]),
                         ("breakdown", {"bad": {}}), ("target_input_budget", True)):
        bad = deepcopy(value)
        bad["advice"][key] = invalid
        with pytest.raises(LLMTransportError, match="invalid semantic preflight receipt"):
            guard.observe(bad)
    assert guard.observe(value)
    with pytest.raises(LLMTransportError, match="duplicate"):
        guard.observe({"event": "provider_started"})
    guard.finish()


def test_auxiliary_compact_and_transaction_receipt_contract(auxiliary_factory):
    compact = auxiliary_factory("compact", "endpoint", "model", "openai_response")
    with pytest.raises(LLMTransportError, match="invalid semantic compact receipt"):
        compact.observe({"event": "semantic_compact", "output": [1], "usage": {}, "diagnostics": {}})
    assert compact.observe({"event": "semantic_compact", "output": [{"fixture": "opaque"}], "usage": {}, "diagnostics": {}})
    compact.finish()
    transaction = auxiliary_factory("compact_transaction", "endpoint", "model", "openai_response")
    value = {"event": "semantic_compact_transaction", "input_tokens": 12, "usage": {},
             "replay": {"endpoint_id": "endpoint", "model_id": "model", "wire_shape": "openai_response",
                        "payload": {"fixture": "opaque"}, "source_payload": None}}
    for key, invalid in (("endpoint_id", "wrong"), ("model_id", "wrong"), ("wire_shape", "gemini_interactions")):
        bad = deepcopy(value)
        bad["replay"][key] = invalid
        with pytest.raises(LLMTransportError, match="changed endpoint"):
            transaction.observe(bad)
    assert transaction.observe(value)
    transaction.finish()
