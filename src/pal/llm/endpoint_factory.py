"""Default endpoint composition, separate from runtime orchestration."""
from __future__ import annotations

from pathlib import Path

from pal.foundation.http_contracts import HttpPort
from pal.foundation.native_websocket import WebSocketPort
from pal.llm.credentials import LLMCredentialResolver
from pal.llm.endpoint import ShapeEndpointInvoker
from pal.llm.invocation_contracts import ManagedEndpointInvokerPort
from pal.llm.native_model_service import NativeModelHost
from pal.llm.native_model_invocation import NativeProjectionBridge
from pal.llm.response_hooks import ProviderResponseHookRegistry
from pal.llm.transport import DirectEndpointTransport


def build_default_endpoint_invoker(
    *, credentials: LLMCredentialResolver | None = None,
    runtime_root: str | Path | None = None,
    response_hooks: ProviderResponseHookRegistry | None = None,
    native_http: HttpPort | None = None,
    native_ws: WebSocketPort | None = None,
    native_model_host: NativeModelHost | None = None,
    native_projection: bool = False, native_direct_projection: bool = False,
    native_model_auto: bool = False, native_model_required: bool = False,
) -> ManagedEndpointInvokerPort:
    resolver = credentials or LLMCredentialResolver()
    hooks = (ProviderResponseHookRegistry.load(Path(runtime_root or "."), defaults=response_hooks, native_only=True)
             if native_model_required else response_hooks if response_hooks is not None else ProviderResponseHookRegistry.load(Path(runtime_root or ".")))
    if native_projection and native_model_host is None:
        raise RuntimeError("native projection requires the native model host")
    return ShapeEndpointInvoker(
        transport=DirectEndpointTransport(credential_resolver=resolver.resolve_api_key, native_http=native_http, native_ws=native_ws, response_hooks=hooks),
        response_hooks=hooks, native_model_host=native_model_host, native_model_auto=native_model_auto, native_model_required=native_model_required,
        native_projection_bridge=NativeProjectionBridge(native_model_host, direct=native_direct_projection) if native_projection and native_model_host is not None else None,
    )
