"""Endpoint composition and compatibility exports for the JSON transport boundary."""
from __future__ import annotations

from collections.abc import Callable, Iterable, Iterator
from contextlib import closing
from functools import partial
from dataclasses import dataclass, field, replace
from threading import RLock
from typing import Any

from pal.foundation.http_contracts import HttpPort
from pal.foundation.native_websocket import WebSocketPort
from pal.llm.chatgpt import is_chatgpt
from pal.llm.compaction import native_origin
from pal.llm.endpoint_auth import ChatGPTEndpointAuth, EndpointAuth, NativeEndpointAuth
from pal.llm.endpoint_components import EndpointCodec, LLMEndpoint, NativeCodecFence, compile_endpoint_codec
from pal.llm.endpoint_spec import LLMEndpointSpec, endpoint_spec_fingerprint
from pal.llm.http_transport import DefaultSDKClientFactory, SDKClientFactory, SDKJSONTransport
from pal.llm.models import LLMEndpointModel
from pal.llm.model_hooks import ModelHookRegistry
from pal.llm.request_contracts import RequestSubmission
from pal.llm.response_hooks import ProviderResponseHookRegistry
from pal.llm.shapes.base import _JSONFrame
from pal.llm.transport_contracts import (
    AuthenticatedFrameTransport, AuthenticatedTransportRequest, CloseableFrameIterator,
    EncodedTransportRequest, LLMEndpointSpecStaleError, LLMJSONTransportPort, LLMProviderStartedError,
    LLMStreamCancelledError, LLMStreamControl, LLMTransportError, SDKTransportRequest,
)
from pal.llm.websocket_transport import ResponsesWebSocketTransport


def _native_credential_fence(_endpoint: LLMEndpointSpec) -> str | None:
    raise LLMTransportError("native-only endpoint has no Python credential capability")


class NativeFrameFence:
    """Stateless refusal port used only by cold native endpoint bindings."""
    __slots__ = ()

    def frames(self, request: AuthenticatedTransportRequest) -> Iterator[_JSONFrame]:
        raise LLMTransportError("native-only endpoint refuses Python provider frames")

    def activate_endpoint(self, endpoint_id: str) -> None:
        pass

    def close(self) -> None:
        pass


_NATIVE_FRAME_FENCE = NativeFrameFence()


@dataclass
class DirectEndpointTransport:
    """Compile configured endpoints once; inference executes their fixed components."""

    credential_resolver: Callable[[LLMEndpointSpec], str | None]
    # Optional complete transports remain injectable for SDK/loopback tests.
    sdk_transport: Any = None
    websocket_transport: AuthenticatedFrameTransport | None = None
    native_http: HttpPort | None = field(default=None, kw_only=True)
    native_ws: WebSocketPort | None = field(default=None, kw_only=True)
    native_only: bool = field(default=False, kw_only=True)
    _route_identity: Callable[[object], str] = field(default_factory=lambda: native_origin, init=False, repr=False)
    response_hooks: ProviderResponseHookRegistry = field(default_factory=ProviderResponseHookRegistry.builtin)
    model_hooks: ModelHookRegistry = field(default_factory=lambda: ModelHookRegistry({}))
    _endpoints: dict[str, LLMEndpoint] = field(default_factory=dict, init=False, repr=False)
    _fingerprints: dict[str, str] = field(default_factory=dict, init=False, repr=False)
    _lock: RLock = field(default_factory=RLock, init=False, repr=False)

    def require_native_only(self, route_identity: Callable[[object], str]) -> None:
        with self._lock:
            if self._endpoints or self.sdk_transport is not None or self.websocket_transport is not None:
                raise LLMTransportError("native-only binding refuses existing portable provider resources")
            self.native_only = True
            self._route_identity = route_identity
            self.credential_resolver = _native_credential_fence
            self.native_http = None
            self.native_ws = None

    def bind(self, endpoint: LLMEndpointModel | LLMEndpointSpec, *, compiled: EndpointCodec | None = None) -> LLMEndpoint:
        spec = LLMEndpointSpec.from_value(endpoint)
        fingerprint = endpoint_spec_fingerprint(spec)
        previous = None
        with self._lock:
            if self._fingerprints.get(spec.endpoint_id) == fingerprint:
                return self._endpoints[spec.endpoint_id]
            if self.native_only and compiled is not None and not isinstance(compiled.codec, NativeCodecFence):
                raise LLMTransportError("native-only binding refuses a portable compiled endpoint")
            compiled = compiled or compile_endpoint_codec(spec, self.response_hooks, self.model_hooks, native_only=self.native_only, route_identity=self._route_identity)
            # Access profile selects credential/failure policy, never transport.
            http_count_frames = None
            port: AuthenticatedFrameTransport
            if self.native_only:
                auth = NativeEndpointAuth(compiled.spec, _native_credential_fence, force_stream=is_chatgpt(spec))
                port = _NATIVE_FRAME_FENCE
            else:
                auth_type = ChatGPTEndpointAuth if is_chatgpt(spec) else EndpointAuth
                auth = auth_type(compiled.spec, self.credential_resolver)
                if spec.transport == "websocket":
                    if compiled.adapter is not None and compiled.adapter.input_counter is not None:
                        http_count_frames = partial(self._http_count_frames, compiled=compiled)
                    port = self.websocket_transport or ResponsesWebSocketTransport(native_port=self.native_ws)
                elif (self.native_http is not None and self.sdk_transport is None
                      and ((spec.auth_kind == "api_key_ref" and not spec.capabilities_blob.get("access_profile"))
                           or is_chatgpt(spec))):
                    # Explicit native pilot admission: ordinary API-key and verified subscription HTTP only.
                    # A native error never silently retries via a different backend.
                    from pal.llm.native_http_codec import bind_http_endpoint
                    port = bind_http_endpoint(compiled, self.native_http)
                else:
                    port = self.sdk_transport or SDKJSONTransport()
            bound = LLMEndpoint(compiled.spec, compiled.codec, compiled.context, auth, port,
                                response_hooks=compiled.response_hooks, adapter=compiled.adapter,
                                http_count_frames=http_count_frames)
            previous = self._endpoints.get(spec.endpoint_id)
            self._endpoints[spec.endpoint_id] = bound
            self._fingerprints[spec.endpoint_id] = fingerprint
        if previous is not None:
            previous.retire(close_transport=previous.transport is not bound.transport)
        return bound

    def detached_native_binding(self, endpoint: LLMEndpointModel | LLMEndpointSpec) -> LLMEndpoint:
        """Cold observer descriptor; never replace a published endpoint."""
        spec = LLMEndpointSpec.from_value(endpoint)
        with self._lock:
            if not self.native_only:
                raise LLMTransportError("retained recovery requires a native endpoint descriptor")
            compiled = compile_endpoint_codec(spec, self.response_hooks, self.model_hooks, native_only=True, route_identity=self._route_identity)
            auth = NativeEndpointAuth(compiled.spec, _native_credential_fence, force_stream=is_chatgpt(spec))
            return LLMEndpoint(compiled.spec, compiled.codec, compiled.context, auth, _NATIVE_FRAME_FENCE,
                               response_hooks=compiled.response_hooks, adapter=compiled.adapter)

    def is_current_binding(self, binding: LLMEndpoint) -> bool:
        """Compare identity, without publishing an obsolete binding."""
        with self._lock:
            return self._endpoints.get(binding.spec.endpoint_id) is binding

    def _http_count_frames(self, request: AuthenticatedTransportRequest, *, compiled: EndpointCodec) -> Iterator[_JSONFrame]:
        # counting_shape authorized this exact official public TLS counter.
        address = "https://api.openai.com/v1"
        request = replace(request, base_url=address)
        if self.sdk_transport is not None:
            yield from self.sdk_transport.frames(request)
            return
        if self.native_http is not None:
            from pal.llm.native_http_codec import bind_http_endpoint
            count_endpoint = replace(compiled, spec=replace(compiled.spec, base_url=address, transport="http"),
                                     context=replace(compiled.context, base_url=address))
            # This auxiliary operation owns its pool independently of the
            # persistent generation socket. No SDK import on this path.
            with closing(bind_http_endpoint(count_endpoint, self.native_http)) as http:
                yield from http.frames(request)
            return
        # An occasional count owns its HTTP client independently of the persistent socket.
        with closing(SDKJSONTransport()) as http:
            yield from http.frames(request)

    def configure_model_hooks(self, registry: ModelHookRegistry) -> None:
        with self._lock:
            if registry is not self.model_hooks:
                self.model_hooks = registry
                self._fingerprints.clear()

    def configure_response_hooks(self, registry: ProviderResponseHookRegistry) -> None:
        """Future admissions rebind; existing endpoint generations stay frozen."""
        with self._lock:
            if registry is self.response_hooks:
                return
            self.response_hooks = registry
            self._fingerprints.clear()

    def prepare_endpoints(self, endpoints: Iterable[LLMEndpointModel | LLMEndpointSpec]) -> None:
        specs = tuple(LLMEndpointSpec.from_value(endpoint) for endpoint in endpoints)
        # Validate the whole replacement before publishing any new generation.
        staged = tuple(compile_endpoint_codec(spec, self.response_hooks, self.model_hooks, native_only=self.native_only, route_identity=self._route_identity) for spec in specs)
        for compiled in staged:
            self.bind(compiled.spec, compiled=compiled)
        live = {spec.endpoint_id for spec in specs}
        retired = []
        with self._lock:
            for key in tuple(self._endpoints):
                if key not in live:
                    retired.append(self._endpoints.pop(key))
                    self._fingerprints.pop(key, None)
            retained_ports = {id(endpoint.transport) for endpoint in self._endpoints.values()}
        for endpoint in retired:
            endpoint.retire(close_transport=id(endpoint.transport) not in retained_ports)

    def frames(self, endpoint: LLMEndpointModel, request: EncodedTransportRequest) -> Iterator[_JSONFrame]:
        if self.native_only:
            raise LLMTransportError("native-only endpoint refuses Python provider frames")
        yield from self.bind(endpoint).frames(request)

    def resume_subscription(self, endpoint: LLMEndpointModel) -> None:
        self.bind(endpoint).auth.resume()

    def refresh_credentials(self) -> bool:
        if self.native_only:
            self.close()  # cold binding retirement, no Python secret access
            return True
        owner = getattr(self.credential_resolver, "__self__", None)
        refresh = getattr(owner, "refresh", None)
        if not callable(refresh):
            return False
        refresh()
        self.close()
        return True

    def _ports(self) -> tuple[AuthenticatedFrameTransport, ...]:
        with self._lock:
            ports = {id(endpoint.transport): endpoint.transport for endpoint in self._endpoints.values()}
            for port in (self.sdk_transport, self.websocket_transport):
                if isinstance(port, AuthenticatedFrameTransport):
                    ports[id(port)] = port
        return tuple(port for port in ports.values() if isinstance(port, AuthenticatedFrameTransport))

    def activate_endpoint(self, endpoint_id: str) -> None:
        for port in self._ports():
            port.activate_endpoint(endpoint_id)
        # Preserve the audited lifecycle shim for legacy injected SDK clients.
        if not isinstance(self.sdk_transport, AuthenticatedFrameTransport):
            activate = getattr(self.sdk_transport, "activate_endpoint", None)
            if callable(activate):
                activate(endpoint_id)

    def close(self) -> None:
        with self._lock:
            endpoints = tuple(self._endpoints.values())
            self._endpoints.clear()
            self._fingerprints.clear()
        for endpoint in endpoints:
            endpoint.retire()
        bound_ports = {id(endpoint.transport) for endpoint in endpoints}
        for port in (self.sdk_transport, self.websocket_transport):
            if id(port) not in bound_ports and isinstance(port, AuthenticatedFrameTransport):
                port.close()
        if not isinstance(self.sdk_transport, AuthenticatedFrameTransport):
            close = getattr(self.sdk_transport, "close", None)
            if callable(close):
                close()


# Compatibility name for existing callers; composition is transport-neutral.
DirectSDKTransport = DirectEndpointTransport
