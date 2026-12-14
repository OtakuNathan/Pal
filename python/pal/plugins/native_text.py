"""Language facet for one resident-bound isolated text run."""
from __future__ import annotations

from collections.abc import Awaitable, Callable
import math
from typing import Literal, TypeAlias

from pal.shared.isolated_text import IsolatedTextRequest, TextCompletion, TextEndpoint, TextMeasurement
from pal.shared.native_text_endpoint import text_endpoint_from_capture


# The bound exchange owns correlation and submission. An endpoint ID names a
# slot in the resident's captured set. No binding or configuration is supplied
# by the caller to authorize generation.
TextRequestWire: TypeAlias = tuple[Literal["measure", "generate"], str, str, str, str, str, int, str | None, int]
MeasurementWire: TypeAlias = tuple[Literal["measurement"], bool, int]
CompletionWire: TypeAlias = tuple[Literal["completion"], str, Literal["stop", "length"], int, int, float]
FailureWire: TypeAlias = tuple[Literal["failure"], Literal["not_submitted", "unknown", "submitted"], str, str]
TextResultWire: TypeAlias = MeasurementWire | CompletionWire | FailureWire
TextExchange: TypeAlias = Callable[[TextRequestWire], Awaitable[TextResultWire]]


class TextInvocationError(RuntimeError):
    def __init__(self, submission: str, kind: str, diagnostic: str):
        self.submission = submission
        self.kind = kind
        self.diagnostic = diagnostic
        super().__init__(f"isolated text {kind} ({submission}): {diagnostic}")


class NativeTextRun:
    """Read pre-captured public facts synchronously and await physical receipts."""

    def __init__(self, default: str | None, captures: tuple[tuple[str, str], ...], exchange: TextExchange):
        self._endpoints = {key: text_endpoint_from_capture(key, payload) for key, payload in captures}
        if not captures or len(captures) != len(self._endpoints) or (default is not None and default not in self._endpoints):
            raise ValueError("invalid isolated text endpoint set")
        self._default = default
        self._exchange: TextExchange | None = exchange

    def retire(self) -> None:
        """Revoke future reads including cache hits. The owner joins admitted calls."""
        self._exchange = None
        self._endpoints.clear()

    def capture(self, preferred: str | None = None) -> TextEndpoint:
        key = self._default if preferred is None else preferred
        if self._exchange is None:
            raise RuntimeError("isolated text endpoint configuration changed during the run")
        if key is None or key not in self._endpoints:
            raise ValueError("uncaptured isolated text endpoint")
        return self._endpoints[key]

    async def _invoke(self, operation: Literal["measure", "generate"], request: IsolatedTextRequest) -> MeasurementWire | CompletionWire:
        key = request.endpoint.endpoint_id
        exchange = self._exchange
        if exchange is None or self.capture(key) is not request.endpoint:
            raise RuntimeError("isolated text endpoint configuration changed during the run")
        policy = request.policy
        seconds = policy.timeout_seconds
        if (type(seconds) not in (int, float) or not 0 < seconds <= 0xffffffff / 1000
                or type(policy.max_output_tokens) is not int or not 0 < policy.max_output_tokens < 2**64):
            raise ValueError("invalid isolated text limits")
        result = await exchange((operation, key, request.scope, request.purpose, request.system, request.user,
                                 policy.max_output_tokens, policy.thinking_level, math.ceil(seconds * 1000)))
        if result[0] == "failure":
            raise TextInvocationError(result[1], result[2], result[3])
        return result

    async def measure(self, request: IsolatedTextRequest) -> TextMeasurement:
        result = await self._invoke("measure", request)
        if result[0] != "measurement":
            raise TextInvocationError("unknown", "protocol", "expected measurement")
        return TextMeasurement(result[1], result[2])

    async def generate(self, request: IsolatedTextRequest) -> TextCompletion:
        result = await self._invoke("generate", request)
        if result[0] != "completion":
            raise TextInvocationError("unknown", "protocol", "expected completion")
        return TextCompletion(result[1], result[2], result[3], result[4], result[5])
