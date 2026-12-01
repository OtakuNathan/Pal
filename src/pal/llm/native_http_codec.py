"""Provider-side composition above the dumb HTTP port.

The existing EndpointCodec already binds address, IR shape codec and model rule.
This compatibility path adds the final HTTP wire codec as a bound strategy. It is the
only place that knows provider URL, auth/header conventions, terminal marker,
continuation and response interpretation. The native ordinary HTTP path is opt-in.
"""
from __future__ import annotations

import hashlib
import json
from collections import deque
from collections.abc import Iterator, Mapping
from dataclasses import dataclass
from threading import RLock
from typing import Any, Protocol
from urllib.parse import urlsplit

from pal.llm.chatgpt import is_chatgpt
from pal.llm.endpoint_components import EndpointCodec
from pal.llm.ir import WireShape
from pal.llm.shapes.base import _JSONFrame
from pal.llm.transport_contracts import (
    AuthenticatedTransportRequest, LLMHTTPTransportError, LLMProviderStartedError, LLMTransportError,
)
from pal.shared.json_values import thaw_json
from pal.foundation.http_contracts import (
    FailureExtent, Framing, HttpActivity, HttpChunk, HttpHead, HttpPort, HttpConnectionPool, HttpRequest,
    HttpTransportError, SseEvent,
)


@dataclass(frozen=True)
class HttpPlan:
    request: HttpRequest
    previous_id: str | None = None
    stores_prefix: bool = False


class ProviderHttpCodec(Protocol):
    terminal_markers: frozenset[str]
    def plan(self, request: AuthenticatedTransportRequest, *, allow_prefix: bool, known_parents: set[str]) -> HttpPlan: ...
    def recover(self, plan: HttpPlan, error: ProviderHttpError) -> bool: ...
    def stored_parent(self, plan: HttpPlan, frame: _JSONFrame) -> str | None: ...


class ProviderHttpError(LLMHTTPTransportError):
    def __init__(self, head: HttpHead, payload: Mapping[str, Any]) -> None:
        headers = {name.lower(): value for name, value in head.headers}
        request_id = headers.get("x-request-id", headers.get("request-id", b"")).decode("utf-8", "replace")
        super().__init__(payload, status=head.status, request_id=request_id)
        self.args = (f"provider HTTP status {head.status}",)
        self.retry_after = headers.get("retry-after", b"").decode("ascii", "replace") or None


class _BaseCodec:
    terminal_markers: frozenset[str] = frozenset()
    routes: Mapping[str, str] = {}

    def address(self, request: AuthenticatedTransportRequest) -> str:
        return request.base_url.rstrip("/")

    def route(self, request: AuthenticatedTransportRequest, body: dict[str, Any]) -> str:
        path = self.routes.get(request.operation)
        if path is None:
            raise LLMTransportError("operation unsupported by bound HTTP codec")
        return path

    def headers(self, request: AuthenticatedTransportRequest) -> dict[str, str]:
        return {}

    def payload(self, request: AuthenticatedTransportRequest) -> dict[str, Any]:
        # Same top-level replacement contract as Pal request_hooks.
        payload = {**thaw_json(request.payload), **thaw_json(request.extra_body)}
        if request.operation == "generate":
            payload["stream"] = bool(request.stream)
        return payload

    def complete_plan(self, request: AuthenticatedTransportRequest, payload: dict[str, Any],
                      *, previous_id: str | None = None, stores_prefix: bool = False) -> HttpPlan:
        stream = request.stream and request.operation == "generate"
        headers = {"content-type": "application/json", "accept": "text/event-stream" if stream else "application/json"}
        headers.update(self.headers(request))
        extra = payload.pop("extra_headers", {})
        if not isinstance(extra, Mapping):
            raise LLMTransportError("extra_headers must be an object")
        headers.update({str(name).lower(): str(value) for name, value in extra.items()})
        path = self.route(request, payload)
        return HttpPlan(HttpRequest("POST", self.address(request) + "/" + path,
                                    tuple((name, value.encode()) for name,value in headers.items()),
                                    json.dumps(payload, ensure_ascii=False, separators=(",", ":"), allow_nan=False).encode(),
                                    Framing.AUTO_SSE if stream else Framing.BYTES,
                                    round(request.timeout_seconds * 1000), 64 * 1024 * 1024),
                        previous_id, stores_prefix)

    def plan(self, request: AuthenticatedTransportRequest, *, allow_prefix: bool, known_parents: set[str]) -> HttpPlan:
        return self.complete_plan(request, self.payload(request))

    def recover(self, plan: HttpPlan, error: ProviderHttpError) -> bool:
        return False

    def stored_parent(self, plan: HttpPlan, frame: _JSONFrame) -> str | None:
        return None


class _OpenAIHeaders(_BaseCodec):
    terminal_markers = frozenset({"[DONE]"})

    def headers(self, request: AuthenticatedTransportRequest) -> dict[str, str]:
        return {"authorization": "Bearer " + request.api_key} if request.api_key else {}


class OpenAICompletionHttpCodec(_OpenAIHeaders):
    routes = {"generate": "chat/completions"}

    def payload(self, request: AuthenticatedTransportRequest) -> dict[str, Any]:
        payload = super().payload(request)
        if request.stream:
            payload.setdefault("stream_options", {"include_usage": True})
        return payload


class OpenAIResponsesHttpCodec(_OpenAIHeaders):
    routes = {"generate": "responses", "compact": "responses/compact", "input_tokens": "responses/input_tokens"}


class AnthropicMessagesHttpCodec(_BaseCodec):
    routes = {"generate": "messages", "input_tokens": "messages/count_tokens"}

    def address(self, request: AuthenticatedTransportRequest) -> str:
        base = super().address(request)
        return base if urlsplit(base).path.endswith("/v1") else base + "/v1"

    def headers(self, request: AuthenticatedTransportRequest) -> dict[str, str]:
        return {"anthropic-version": "2023-06-01", "x-api-key": request.api_key}


class GeminiInteractionsHttpCodec(_BaseCodec):
    routes = {"generate": "interactions"}
    terminal_markers = frozenset({"[DONE]"})

    def route(self, request: AuthenticatedTransportRequest, body: dict[str, Any]) -> str:
        if request.operation == "input_tokens":
            return str(body["generateContentRequest"]["model"]).lstrip("/") + ":countTokens"
        return super().route(request, body)

    def headers(self, request: AuthenticatedTransportRequest) -> dict[str, str]:
        return {"x-goog-api-key": request.api_key, "api-revision": "2026-05-20"}

    def plan(self, request: AuthenticatedTransportRequest, *, allow_prefix: bool, known_parents: set[str]) -> HttpPlan:
        payload = self.payload(request)
        payload.pop("previous_interaction_id", None)
        previous = None
        prefix = request.response_prefix
        if allow_prefix and prefix is not None and prefix.response_id in known_parents:
            previous = prefix.response_id
            payload.update(previous_interaction_id=previous, input=payload["input"][prefix.length:])
        return self.complete_plan(request, payload, previous_id=previous, stores_prefix=bool(payload.get("store")))

    def recover(self, plan: HttpPlan, error: ProviderHttpError) -> bool:
        if plan.previous_id is None or error.status != 404:
            return False
        detail = error.payload.get("error", {})
        if not isinstance(detail, Mapping):
            return False
        message = str(detail.get("message", "")).lower()
        return (detail.get("status") == "NOT_FOUND" and message == "requested entity was not found.") or (
            ("not found" in message or "expired" in message) and (
                plan.previous_id.lower() in message or "previous interaction" in message or "previous_interaction_id" in message))

    def stored_parent(self, plan: HttpPlan, frame: _JSONFrame) -> str | None:
        if not plan.stores_prefix:
            return None
        interaction = frame.payload.get("interaction", frame.payload)
        if isinstance(interaction, Mapping) and interaction.get("status") in {"completed", "requires_action"} and interaction.get("id"):
            return str(interaction["id"])
        return None


# One-time strategy selection at binding. No wire-shape dispatch in HttpPort.
CODECS: Mapping[WireShape, ProviderHttpCodec] = {
    WireShape.OPENAI_COMPLETION: OpenAICompletionHttpCodec(),
    WireShape.OPENAI_RESPONSE: OpenAIResponsesHttpCodec(),
    WireShape.ANTHROPIC_MESSAGES: AnthropicMessagesHttpCodec(),
    WireShape.GEMINI_INTERACTIONS: GeminiInteractionsHttpCodec(),
}


def _object(data: str | bytes) -> dict[str, Any]:
    try:
        value = json.loads(data)
    except (ValueError, UnicodeError) as exc:
        raise LLMProviderStartedError("provider payload was not a JSON object") from exc
    if not isinstance(value, dict):
        raise LLMProviderStartedError("provider payload was not a JSON object")
    return value


def supports_native_http(endpoint: EndpointCodec) -> bool:
    spec = endpoint.spec
    return spec.transport == "http" and (
        (spec.auth_kind == "api_key_ref" and not spec.capabilities_blob.get("access_profile"))
        or is_chatgpt(spec)
    )


class BoundProviderHttp:
    """One bound endpoint: existing address + shape codec + model rule,
    plus a final HTTP-wire codec and injected generic transport port.
    """
    def __init__(self, endpoint: EndpointCodec, port: HttpPort, codec: ProviderHttpCodec) -> None:
        if endpoint.spec.transport != "http" or not supports_native_http(endpoint):
            raise LLMTransportError("endpoint has no supported native HTTP binding")
        rule = endpoint.adapter
        if rule is None:
            raise LLMTransportError("endpoint has no bound model rule")
        operations = {"generate"}
        if rule.compaction_strategy == "openai_responses":
            operations.add("compact")
        if rule.input_counter is not None:
            operations.add("input_tokens")
        self._operations = frozenset(operations)
        self.endpoint = endpoint
        self.codec = codec
        self.port = port
        self._lock = RLock()
        self._pool: HttpConnectionPool | None = None
        self._fingerprint: str | None = None
        self._parents: deque[str] = deque(maxlen=256)
        self._closed = False

    def activate_endpoint(self, endpoint_id: str) -> None:
        with self._lock:
            if endpoint_id != self.endpoint.spec.endpoint_id:
                self._retire()

    def _retire(self) -> None:
        if self._pool is not None:
            self._pool.close()
            self._pool = None
            self._fingerprint = None
            self._parents.clear()

    def close(self) -> None:
        with self._lock:
            self._closed = True
            self._retire()

    def _admit(self, request: AuthenticatedTransportRequest) -> tuple[HttpConnectionPool, set[str]]:
        spec = self.endpoint.spec
        if (request.endpoint_id != spec.endpoint_id or request.wire_shape != self.endpoint.context.wire_shape
                or request.base_url != spec.base_url):
            raise LLMTransportError("request does not match the bound endpoint")
        if request.operation not in self._operations:
            raise LLMTransportError("operation not authorized by bound model rule")
        fingerprint = hashlib.sha256(request.api_key.encode()).hexdigest()
        # Identity isolation is an upper-layer policy. HTTP receives a pool owner.
        with self._lock:
            if self._closed:
                raise LLMTransportError("bound endpoint closed")
            if self._pool is None or fingerprint != self._fingerprint:
                self._retire()
                self._pool = self.port.open_pool()
                self._fingerprint = fingerprint
            return self._pool, set(self._parents)

    def frames(self, request: AuthenticatedTransportRequest) -> Iterator[_JSONFrame]:
        pool, parents = self._admit(request)
        plan = self.codec.plan(request, allow_prefix=True, known_parents=parents)
        recovered = False
        while True:
            try:
                for frame in self._attempt(request, pool, plan):
                    parent = self.codec.stored_parent(plan, frame)
                    if parent:
                        with self._lock:
                            if self._pool is pool:
                                self._parents.append(parent)
                    yield frame
                return
            except ProviderHttpError as error:
                if recovered or not self.codec.recover(plan, error):
                    raise
                if request.stream_control is not None:
                    request.stream_control.raise_if_cancelled()
                recovered = True
                plan = self.codec.plan(request, allow_prefix=False, known_parents=parents)

    def _attempt(self, request: AuthenticatedTransportRequest, pool: HttpConnectionPool, plan: HttpPlan) -> Iterator[_JSONFrame]:
        control = request.stream_control
        if control is not None:
            control.raise_if_cancelled()
        if request.on_wire_send is not None:
            request.on_wire_send(plan.previous_id is not None, len(plan.request.body or b""))
        head = None
        chunks = bytearray()
        sequence = 0
        observations = pool.exchange(plan.request, cancellation=control)
        try:
            for observation in observations:
                if isinstance(observation, HttpHead):
                    head = observation
                    if 200 <= head.status < 300:
                        if control is not None:
                            control.mark_provider_started()
                        if request.on_submitted is not None:
                            request.on_submitted()
                    continue
                if head is None:
                    raise LLMTransportError("HTTP observations lack response head")
                accepted = 200 <= head.status < 300
                if control is not None and accepted:
                    control.touch_network()
                if isinstance(observation, HttpActivity):
                    continue
                if isinstance(observation, HttpChunk):
                    chunks.extend(observation.data)
                    continue
                if isinstance(observation, SseEvent):
                    if not accepted:
                        chunks.extend(observation.data.encode())
                        continue
                    if observation.data in self.codec.terminal_markers:
                        # Provider codec owns this marker, not HTTP/SSE.
                        return
                    yield _JSONFrame(sequence, _object(observation.data))
                    sequence += 1
            if head is None:
                raise LLMTransportError("HTTP exchange ended without response head")
            if not 200 <= head.status < 300:
                try:
                    body = json.loads(chunks)
                except (ValueError, UnicodeError):
                    body = {}
                raise ProviderHttpError(head, body if isinstance(body, Mapping) else {})
            if chunks:
                yield _JSONFrame(sequence, _object(bytes(chunks)))
        except HttpTransportError as error:
            if error.extent != FailureExtent.NOT_CONNECTED:
                raise LLMProviderStartedError(str(error)) from error
            raise LLMTransportError(str(error)) from error
        finally:
            # An upper codec may stop before transport EOF (e.g. sentinel).
            # Close the owning iterator so its native request is joined.
            close = getattr(observations, "close", None)
            if close is not None:
                close()


def bind_http_endpoint(endpoint: EndpointCodec, port: HttpPort, *,
                       codecs: Mapping[WireShape, ProviderHttpCodec] = CODECS) -> BoundProviderHttp:
    """Composition root only. External code may supply its own codec registry."""
    return BoundProviderHttp(endpoint, port, codecs[endpoint.context.wire_shape])
