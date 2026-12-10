"""Semantic model RPC frame admission, independent of transport and effects."""
from __future__ import annotations

from collections.abc import Callable, Mapping
from typing import Any, Protocol, TypeGuard, cast

from pal.foundation.native_contracts import bind_native_factory
from pal.llm.transport_contracts import LLMTransportError


class SemanticReceiptGuard(Protocol):
    def observe(self, event: Mapping[str, Any]) -> str: ...
    def finish(self, attempt_ids: tuple[str, ...]) -> bool: ...


def _attempt_id(value: object) -> TypeGuard[str]:
    return (type(value) is str and 1 <= len(value) <= 128
            and all(char.isascii() and (char.isalnum() or char in "_-") for char in value))


class PortableSemanticReceiptGuard:
    """Explicit legacy data oracle, never selected after a native refusal."""

    def __init__(self, request_id: str) -> None:
        self.request_id = request_id
        self.sequence = 0
        self.terminal = False
        self.retry_origin = ""
        self.retry_index = 0
        self.accepted_id = ""
        self.observed_attempts: set[str] = set()
        self.finished = False

    def observe(self, event: Mapping[str, Any]) -> str:
        kind = event.get("event")
        identity: Any
        if kind == "semantic_retry":
            identity, index, delay, reason = (event.get("attempt_id"), event.get("index"),
                                               event.get("delay_ms"), event.get("reason_code"))
            if (set(event) != {"event", "attempt_id", "index", "delay_ms", "reason_code", "usage"}
                    or self.accepted_id or self.terminal or self.sequence or not _attempt_id(identity)
                    or type(index) is not int or index != self.retry_index
                    or type(delay) is not int or not 500 <= delay <= 40000
                    or type(reason) is not int or not 0 <= reason <= 16):
                raise LLMTransportError("invalid semantic retry attempt receipt")
            if not self.retry_origin:
                self.retry_origin = identity
            elif identity != f"{self.retry_origin}-retry-{index}":
                raise LLMTransportError("semantic retry attempt identity changed")
            self.retry_index += 1
        elif kind == "provider_started":
            identity = event.get("attempt_id", self.request_id)
            if (self.accepted_id or self.terminal or not isinstance(identity, str) or not identity
                    or self.retry_origin and identity != f"{self.retry_origin}-retry-{self.retry_index}"):
                raise LLMTransportError("semantic provider acceptance has wrong attempt identity")
            self.accepted_id = identity
            return identity
        elif kind == "semantic_preflight":
            if (set(event) != {"event", "target_input_budget", "reserved_output_tokens", "response"}
                    or self.accepted_id or self.terminal or self.sequence or self.retry_index
                    or not isinstance(event["response"], Mapping)
                    or type(event["target_input_budget"]) is not int or event["target_input_budget"] <= 0
                    or type(event["reserved_output_tokens"]) is not int or event["reserved_output_tokens"] <= 0):
                raise LLMTransportError("invalid semantic compact advice")
            self.terminal = True
        elif kind == "semantic_attempt":
            keys = {"event", "attempt_id", "status", "usage", "provider_generation_id", "returned_model",
                    "actual_provider", "service_tier", "error_type"}
            identity = event.get("attempt_id")
            if (set(event) != keys or self.terminal or not self.accepted_id or not _attempt_id(identity)
                    or identity in self.observed_attempts
                    or (not self.observed_attempts and identity != self.accepted_id)
                    or event["status"] not in {"success", "failed"}
                    or any(type(event[key]) is not str for key in keys - {"event", "usage"})):
                raise LLMTransportError("invalid semantic physical attempt receipt")
            self.observed_attempts.add(identity)
        else:
            if (self.terminal or not self.accepted_id or kind != "semantic_update"
                    or type(event.get("sequence")) is not int or event["sequence"] != self.sequence):
                raise LLMTransportError("invalid semantic broker update sequence")
            if not isinstance(event.get("response"), Mapping):
                raise LLMTransportError("invalid semantic broker response")
            self.sequence += 1
            if event.get("delta_kind") == "state":
                self.terminal = True
        return ""

    def finish(self, attempt_ids: tuple[str, ...]) -> bool:
        if self.finished or not self.terminal:
            raise LLMTransportError("semantic broker omitted terminal response")
        if self.observed_attempts and not set(attempt_ids).issubset(self.observed_attempts):
            raise LLMTransportError("semantic terminal attempt identities do not match receipts")
        self.finished = True
        return bool(self.observed_attempts)


_Receipt = tuple[int, str, bool]


class _Owner(Protocol):
    def observe(self, event: dict[str, Any]) -> _Receipt: ...
    def finish(self, attempt_ids: tuple[str, ...]) -> _Receipt: ...


class _Module(Protocol):
    ROLE_SEMANTIC_RECEIPT_ENABLED: int
    def RoleSemanticReceipt(self, version: int, request_id: str) -> _Owner: ...


_DIAGNOSTICS = {
    1: "native semantic receipt contract unavailable",
    2: "semantic receipt used on a different owner thread",
    3: "invalid semantic retry attempt receipt",
    4: "semantic provider acceptance has wrong attempt identity",
    5: "invalid semantic compact advice",
    6: "invalid semantic physical attempt receipt",
    7: "invalid semantic broker update sequence",
    8: "semantic broker omitted terminal response",
    9: "semantic terminal attempt identities do not match receipts",
    10: "semantic retry attempt identity changed",
    11: "invalid semantic broker response",
}


class NativeSemanticReceiptGuard:
    def __init__(self, owner: _Owner) -> None:
        self._owner = owner

    @staticmethod
    def _check(receipt: _Receipt) -> tuple[str, bool]:
        code, identity, explicit = receipt
        if code:
            raise LLMTransportError(_DIAGNOSTICS.get(code, "unknown native semantic receipt failure"))
        return identity, explicit

    def observe(self, event: Mapping[str, Any]) -> str:
        # Actual RPC data are decoded JSON dictionaries.
        raw = event if isinstance(event, dict) else dict(event)
        return self._check(self._owner.observe(raw))[0]

    def finish(self, attempt_ids: tuple[str, ...]) -> bool:
        return self._check(self._owner.finish(tuple(attempt_ids)))[1]


def bind_native_semantic_receipt_factory(module: object) -> Callable[[str], SemanticReceiptGuard]:
    native = cast(_Module, module)
    factory = bind_native_factory(lambda: ((native.ROLE_SEMANTIC_RECEIPT_ENABLED,), native.RoleSemanticReceipt),
                                  (1,), "native semantic model receipt contract unavailable")
    return lambda request: NativeSemanticReceiptGuard(factory(1, request))
