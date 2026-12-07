"""Typed failure facts crossing into the native retry policy compiler."""
from __future__ import annotations

from collections.abc import Callable, Mapping
from dataclasses import dataclass
import random

from pal.llm.chatgpt import PROFILE, QUOTA_CODE
from pal.llm.native_model_service import NativeModelError, SubmissionExtent
from pal.llm.transport_contracts import LLMHTTPTransportError, LLMProviderStartedError


_REASONS = (
    "request", "credential", "connection", "rate_limit", "server", "response_error", "decode_error",
    "timeout", "unknown", "local_state", "endpoint_spec_stale", "item_conflict", "provider_started",
    "subscription_usage_limit", "subscription_auth", "subscription_request", "bad_request",
)
def retry_reason(code: int) -> str:
    if type(code) is not int or not 0 <= code < len(_REASONS):
        raise ValueError("invalid native retry reason")
    return _REASONS[code]


RetryInput = tuple[int, int, int, int, int, bool, bool, bool, int, int, int]
RetryWireDecision = tuple[int, bool, bool, int]
RetryCompiler = Callable[[RetryInput], RetryWireDecision]


@dataclass(frozen=True, slots=True)
class NativeRetryDecision:
    reason: str
    provider_started: bool
    retry: bool
    delay_ms: int


def retry_input(error: Exception, *, attempt: int, limit: int, accepted: bool, semantic: bool,
                fallback: Callable[[], str], entropy: int | None = None) -> RetryInput:
    native = None
    http = None
    current: BaseException | None = error
    seen: set[int] = set()
    while current is not None and id(current) not in seen:
        seen.add(id(current))
        if isinstance(current, NativeModelError) and native is None:
            native = current.failure
        if isinstance(current, LLMHTTPTransportError) and http is None:
            http = current
        current = current.__cause__ or current.__context__
    access = 0
    if native is not None and native.access is not None:
        evidence = native.access
        if evidence.profile == PROFILE:
            access = 1 if evidence.code == QUOTA_CODE else (
                2 if evidence.code in {"reauthorization_required", "plan_permission_missing"} else
                3 if evidence.retryable else 4)
        elif evidence.profile == "api_key_ref" and evidence.code == "credential_unavailable":
            access = 5
    status = http.status if http is not None else native.http_status if native is not None else None
    detail = http.payload if http is not None else native.provider_detail if native is not None else None
    item = detail.get("error") if isinstance(detail, Mapping) else None
    conflict = isinstance(item, Mapping) and item.get("code") == "item_conflict"
    reason = "unknown" if native is not None or http is not None else fallback()
    if reason not in _REASONS:
        reason = "unknown"
    accepted = accepted or isinstance(error, LLMProviderStartedError)
    return (_REASONS.index(reason), int(native.kind) + 1 if native is not None else 0,
                     int(native.extent) if native is not None else int(SubmissionExtent.NOT_SUBMITTED), status or 0, access,
                     conflict, accepted, semantic, attempt, limit,
                     random.randrange(1_000_001) if entropy is None else entropy)


def decide_retry(compiler: RetryCompiler, error: Exception, *, attempt: int, limit: int,
                 accepted: bool, semantic: bool, fallback: Callable[[], str],
                 entropy: int | None = None) -> NativeRetryDecision:
    wire = compiler(retry_input(error, attempt=attempt, limit=limit, accepted=accepted, semantic=semantic,
                                fallback=fallback, entropy=entropy))
    kind, started, retry, delay = wire
    if (type(kind) is not int or not 0 <= kind < len(_REASONS) or type(started) is not bool or type(retry) is not bool
            or type(delay) is not int or retry and (started or not 500 <= delay <= 40_000) or not retry and delay != 0):
        raise RuntimeError("invalid native retry policy receipt")
    return NativeRetryDecision(_REASONS[kind], started, retry, delay)
