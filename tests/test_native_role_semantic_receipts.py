"""Passive semantic model response envelopes; no provider or tool execution."""
from __future__ import annotations

from copy import deepcopy

import pytest

from tests.legacy_host.role.semantic_receipts import PortableSemanticReceiptGuard, bind_native_semantic_receipt_factory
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




@pytest.fixture(params=["portable", "native"])
def auxiliary_factory(request, native_module):
    from tests.legacy_host.role.semantic_receipts import PortableSemanticAuxiliaryGuard, bind_native_semantic_auxiliary_factory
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
