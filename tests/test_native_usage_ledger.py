"""Independent legacy accounting parity for the native resident ledger."""
from __future__ import annotations

from concurrent.futures import ThreadPoolExecutor
from random import Random

import pytest

from pal.llm.attempts import LLMAttemptResult
from pal.llm.ir import LLMUsageIR
from pal.llm.native_model_service import NativeModelHost
from pal.llm.native_usage import NativeUsageAccountingError, NativeUsageLedger, UsageCode
from pal.llm.usage import LLMUsageLedger
from tests.test_native_live_bridge import native_module  # noqa: F401


def test_native_usage_ledger_matches_independent_legacy_events(native_module):
    host = NativeModelHost(native_module)
    try:
        native = NativeUsageLedger(host, scope="fixture")
        legacy = LLMUsageLedger(scope="fixture")
        legacy.started_at = native.started_at
        assert native.snapshot() == legacy.snapshot()
        rng = Random(134)
        fields = ("input_tokens", "output_tokens", "cached_input_tokens", "cache_write_input_tokens", "reasoning_tokens", "cost")
        ids = ("alpha", " β ", "", "gamma")
        for i in range(240):
            selected = rng.randrange(4)
            endpoint_id = rng.choice(ids)
            identity = dict(endpoint_id=endpoint_id, model_id="model-" + str(i % 2), provider="fixture")
            usage = LLMUsageIR(
                input_tokens=rng.randrange(-2, 1000), uncached_input_tokens=rng.randrange(200),
                cached_input_tokens=rng.randrange(500), cache_write_input_tokens=rng.randrange(20),
                output_tokens=rng.randrange(100), reasoning_tokens=rng.randrange(20),
                reasoning_tokens_reported=bool(rng.randrange(2)), cost=rng.randrange(20) / 8,
                reported=bool(rng.randrange(2)), usage_anomaly=rng.choice(("", "a", "b", "a,b")),
                reported_fields=tuple(name for name in fields if rng.randrange(2)),
                input_accounting=rng.choice(("unknown", "aggregate")),
            )
            if selected == 0:
                args = dict(**identity, usage=usage, provider_response_count=rng.randrange(-1, 4),
                            usage_accounted=bool(rng.randrange(2)))
                native.record_success(**args)
                legacy.record_success(**args)
            elif selected == 1:
                attempt = LLMAttemptResult(
                    attempt_id=str(rng.randrange(20)), **identity,
                    status=rng.choice(("success", "failed", "cancelled")), usage=usage,
                    operation=rng.choice(("generate", "compact", "keepalive")),
                    estimated_cost=rng.randrange(20) / 16,
                )
                assert native.record_attempt(attempt) == legacy.record_attempt(attempt)
            elif selected == 2:
                native.record_failed_attempt(**identity)
                legacy.record_failed_attempt(**identity)
            else:
                native.record_failed_request(endpoint_id=endpoint_id)
                legacy.record_failed_request(endpoint_id=endpoint_id)
            actual, expected = native.snapshot(), legacy.snapshot()
            assert actual == expected
            assert tuple(actual) == tuple(expected)
    finally:
        host.close()


def test_native_usage_refusal_is_atomic(native_module):
    host = NativeModelHost(native_module)
    try:
        ledger = NativeUsageLedger(host)
        ledger.record_success(endpoint_id="first", model_id="m", provider="p",
                              usage=LLMUsageIR(input_tokens=2**63 - 1), provider_response_count=1)
        before = ledger.snapshot()
        with pytest.raises(NativeUsageAccountingError) as overflow:
            ledger.record_success(endpoint_id="other", model_id="m", provider="p",
                                  usage=LLMUsageIR(input_tokens=1), provider_response_count=1)
        assert overflow.value.status is UsageCode.OVERFLOW
        assert ledger.snapshot() == before
        with pytest.raises(NativeUsageAccountingError) as invalid:
            ledger.record_attempt(LLMAttemptResult("bad", "other", "m", "p", "success", LLMUsageIR(cost=float("nan"))))
        assert invalid.value.status is UsageCode.INVALID
        assert ledger.snapshot() == before
    finally:
        host.close()


def test_native_usage_ff_owner_deduplicates_concurrent_receipts(native_module):
    host = NativeModelHost(native_module)
    try:
        ledger = NativeUsageLedger(host)
        events = [LLMAttemptResult(str(i), "e", "m", "p", "success",
                                  LLMUsageIR(input_tokens=10, reported=True)) for i in range(80)]
        def record(event):
            return ledger.record_attempt(event)
        with ThreadPoolExecutor(max_workers=4) as workers:
            accepted = list(workers.map(record, events * 4))
        assert sum(accepted) == len(events)
        snapshot = ledger.snapshot()
        assert snapshot["provider_response_count"] == len(events)
        assert snapshot["input_tokens"] == 10 * len(events)
    finally:
        host.close()
