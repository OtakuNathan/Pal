"""Immutable endpoint composition; credentials and connections remain renewable."""
from __future__ import annotations

from collections.abc import Callable, Iterable, Iterator
from dataclasses import dataclass, field, replace
from threading import RLock

from pal.llm.cache_capabilities import PromptCacheCapabilities
from pal.llm.compaction import native_origin
from pal.llm.model_adapter import BoundModelAdapter, bind_model_adapter
from pal.llm.model_hooks import ModelHookRegistry
from pal.llm.endpoint_auth import EndpointAuth
from pal.llm.chatgpt import is_chatgpt
from pal.llm.endpoint_spec import LLMEndpointSpec
from pal.llm.response_hook_contracts import BoundResponseHooks
from pal.llm.response_hooks import ProviderResponseHookRegistry
from pal.llm.ir import LLMRequestIR, LLMResponseUpdate, WireShape
from pal.llm.shapes import codec_for_shape
from pal.llm.shapes.base import EncodedRequest, ShapeCodec, ShapeContext, _JSONFrame
from pal.llm.response_blocks import ResponseBlockUpdate
from pal.llm.shapes.openai_response import OpenAIResponseCodec
from pal.llm.transport_contracts import (
    AuthenticatedFrameTransport, AuthenticatedTransportRequest, CloseableFrameIterator,
    EncodedTransportRequest,
    LLMEndpointSpecStaleError, LLMTransportError,
)


@dataclass(frozen=True)
class EndpointCodec:
    spec: LLMEndpointSpec
    codec: ShapeCodec
    context: ShapeContext
    response_hooks: BoundResponseHooks = field(default_factory=BoundResponseHooks, kw_only=True)
    adapter: BoundModelAdapter | None = field(default=None, kw_only=True)


@dataclass(frozen=True, slots=True)
class NativeCodecFence:
    """Cold shape identity only; no Python request/response codec authority."""
    wire_shape: WireShape

    def encode(self, request: LLMRequestIR, context: ShapeContext) -> EncodedRequest:
        raise LLMTransportError("native-only endpoint refuses Python request encoding")

    def prepare_keepalive(self, encoded: EncodedRequest, context: ShapeContext) -> EncodedRequest | None:
        raise LLMTransportError("native-only endpoint refuses Python keepalive encoding")

    def decode(self, frames: Iterable[_JSONFrame], context: ShapeContext) -> Iterator[LLMResponseUpdate]:
        raise LLMTransportError("native-only endpoint refuses Python response decoding")

    def split(self, frames: Iterable[_JSONFrame], context: ShapeContext) -> Iterator[ResponseBlockUpdate]:
        raise LLMTransportError("native-only endpoint refuses Python response splitting")


def compile_endpoint_codec(
    spec: LLMEndpointSpec, response_hooks: ProviderResponseHookRegistry | None = None,
    model_hooks: ModelHookRegistry | None = None, *, native_only: bool = False,
    route_identity: Callable[[object], str] = native_origin,
) -> EndpointCodec:
    spec = LLMEndpointSpec.from_value(spec)
    if spec.native_model is not None and not native_only:
        raise LLMTransportError("endpoint declares a native model image; portable composition is forbidden")
    shape = WireShape(spec.wire_shape)
    codec: ShapeCodec = NativeCodecFence(shape) if native_only else codec_for_shape(shape)
    if not native_only and isinstance(codec, OpenAIResponseCodec):
        codec = replace(codec, subscription=is_chatgpt(spec))
    registry = response_hooks if response_hooks is not None else ProviderResponseHookRegistry.builtin()
    adapter = bind_model_adapter(spec, model_hooks, registry, native_only=native_only)
    return EndpointCodec(spec, codec, ShapeContext(
        route_origin=route_identity(spec),
        wire_shape=shape, endpoint_id=spec.endpoint_id, model_id=spec.model_id,
        provider_id=spec.provider, base_url=spec.base_url, capabilities=spec.request_capabilities,
        # Strict endpoints carry identity only. The selected assembly supplies
        # policy on admission; do not run the portable binder at construction.
        native_cache_binding=PromptCacheCapabilities() if native_only else None,
    ), response_hooks=adapter.response_hooks, adapter=adapter)


@dataclass(frozen=True)
class LLMEndpoint(EndpointCodec):
    auth: EndpointAuth
    transport: AuthenticatedFrameTransport
    http_count_frames: Callable[[AuthenticatedTransportRequest], Iterator[_JSONFrame]] | None = field(default=None, kw_only=True)
    _lifetime: "_EndpointLifetime" = field(default_factory=lambda: _EndpointLifetime(), compare=False, repr=False)

    lineage_generation: object = field(default_factory=object, compare=False, repr=False)

    def frames(self, request: EncodedTransportRequest) -> Iterator[_JSONFrame]:
        self._lifetime.acquire()
        try:
            yield from self._frames(request)
        finally:
            if self._lifetime.release():
                self._close_transport()

    def retire(self, *, close_transport: bool = True) -> None:
        if self._lifetime.retire(close_transport=close_transport):
            self._close_transport()

    def _close_transport(self) -> None:
        if isinstance(self.transport, AuthenticatedFrameTransport):
            self.transport.close()

    def _frames(self, request: EncodedTransportRequest) -> Iterator[_JSONFrame]:
        if request.wire_shape != self.context.wire_shape:
            raise ValueError("encoded request does not match the bound endpoint shape")
        credential = self.auth.resolve()
        authenticated = AuthenticatedTransportRequest(
            request_id=request.request_id, endpoint_id=self.spec.endpoint_id,
            wire_shape=self.context.wire_shape, api_key=credential, base_url=self.spec.base_url,
            timeout_seconds=request.timeout_seconds, payload=request.payload, extra_body=request.extra_body,
            stream=self.auth.force_stream or request.stream, stream_control=request.stream_control,
            on_submitted=request.on_submitted, operation=request.operation, response_prefix=request.response_prefix,
            on_wire_send=request.on_wire_send,
        )
        if request.operation == "input_tokens" and self.http_count_frames is not None:
            iterator = self.http_count_frames(authenticated)
        else:
            iterator = self.transport.frames(authenticated)
        try:
            for frame in iterator:
                self.auth.observe(frame)
                yield frame
        except Exception as exc:
            failure = self.auth.failure(exc)
            if failure is exc:
                raise
            raise failure from exc
        finally:
            if isinstance(iterator, CloseableFrameIterator):
                iterator.close()


@dataclass
class _EndpointLifetime:
    _active: int = 0
    _retired: bool = False
    _closed: bool = False
    _close_transport: bool = True
    _lock: RLock = field(default_factory=RLock)

    def acquire(self) -> None:
        with self._lock:
            if self._retired:
                raise LLMEndpointSpecStaleError("endpoint composition retired before submission")
            self._active += 1

    def release(self) -> bool:
        with self._lock:
            self._active -= 1
            return self._claim_close()

    def retire(self, *, close_transport: bool = True) -> bool:
        with self._lock:
            if not self._retired:
                self._close_transport = close_transport
            self._retired = True
            return self._claim_close()

    def _claim_close(self) -> bool:
        if self._retired and self._active == 0 and not self._closed:
            self._closed = True
            return self._close_transport
        return False
