"""Typed resident usage-accounting adapter. No Python aggregate or lock."""
from __future__ import annotations

from datetime import datetime, timezone
from enum import IntEnum
from typing import Any, Protocol

from pal.llm.attempts import LLMAttemptResult
from pal.llm.ir import LLMUsageIR


class UsageCode(IntEnum):
    OK = 0
    UNAVAILABLE = 1
    INVALID = 2
    OVERFLOW = 3
    BUSY = 4


UsageIdentity = tuple[str, str, str]
UsageFacts = tuple[int, int, int, int, int, int, bool, float, bool, bool, str, tuple[str, ...]]
UsageCommand = (
    tuple[int, str, str] | tuple[int, UsageIdentity, UsageFacts, int, bool]
    | tuple[int, UsageIdentity, str, bool, bool, UsageFacts, float]
    | tuple[int, UsageIdentity] | tuple[int, str] | tuple[int]
)
UsageReceipt = tuple[int, bool, dict[str, Any] | None]


class NativeUsageHost(Protocol):
    owns_usage_ledger: bool
    def apply_usage(self, value: UsageCommand) -> UsageReceipt: ...


class NativeUsageAccountingError(RuntimeError):
    def __init__(self, status: UsageCode):
        self.status = status
        super().__init__(f"native usage accounting {status.name.lower()}")


def _facts(usage: LLMUsageIR) -> UsageFacts:
    return (
        int(usage.input_tokens), int(usage.uncached_input_tokens),
        int(usage.cached_input_tokens), int(usage.cache_write_input_tokens),
        int(usage.output_tokens), int(usage.reasoning_tokens),
        bool(usage.reasoning_tokens_reported), float(usage.cost),
        bool(usage.reported), usage.input_accounting == "unknown",
        usage.usage_anomaly, tuple(usage.reported_fields),
    )


class NativeUsageLedger:
    """Process-lifetime statistics owned exclusively by the native model lane."""

    def __init__(self, host: NativeUsageHost, *, scope: str = "resident_process") -> None:
        if not host.owns_usage_ledger:
            raise RuntimeError("native usage accounting contract unavailable")
        self._host = host
        self.scope = str(scope or "resident_process")
        self.started_at = datetime.now(timezone.utc).isoformat()
        self._call((0, self.scope, self.started_at), required=True)

    def belongs_to(self, host: NativeUsageHost) -> bool:
        return self._host is host

    def _call(self, value: UsageCommand, *, required: bool = False) -> tuple[bool, dict[str, Any] | None]:
        code, accepted, snapshot = self._host.apply_usage(value)
        status = UsageCode(code)
        if status is not UsageCode.OK:
            # Accounting refusals are explicit; never claim an event was
            # accepted or silently substitute an independent Python ledger.
            raise NativeUsageAccountingError(status)
        if (required and not accepted) or ((snapshot is not None) != (value[0] == 5)):
            raise NativeUsageAccountingError(UsageCode.INVALID)
        return accepted, snapshot

    def record_success(self, *, endpoint_id: str, model_id: str, provider: str,
                       usage: LLMUsageIR, provider_response_count: int,
                       usage_accounted: bool = False) -> None:
        self._call((1, (str(endpoint_id or ""), str(model_id or ""), str(provider or "")),
                    _facts(usage), int(provider_response_count or 0), bool(usage_accounted)), required=True)

    def record_attempt(self, attempt: LLMAttemptResult) -> bool:
        accepted, _ = self._call((2, (attempt.endpoint_id, attempt.model_id, attempt.provider),
                                 attempt.attempt_id, attempt.status == "success", attempt.operation == "keepalive",
                                 _facts(attempt.usage), float(attempt.estimated_cost or 0.)))
        return accepted

    def record_failed_attempt(self, *, endpoint_id: str, model_id: str, provider: str) -> None:
        self._call((3, (str(endpoint_id or ""), str(model_id or ""), str(provider or ""))), required=True)

    def record_failed_request(self, *, endpoint_id: str = "") -> None:
        self._call((4, endpoint_id), required=True)

    def snapshot(self) -> dict[str, Any]:
        _, value = self._call((5,), required=True)
        if value is None:
            raise NativeUsageAccountingError(UsageCode.INVALID)
        return value
