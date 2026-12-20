from __future__ import annotations

import os
from collections.abc import AsyncIterator
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

from pal.foundation.sidecar import (
    SidecarEndpoint,
    SidecarRpcClient,
    SidecarRpcError,
    cleanup_sidecar_endpoint,
    open_sidecar_connection,
    python_subprocess_env,
    run_blocking,
    start_sidecar_server,
)


ROLE_GATEWAY_TOKEN_ENV = "PAL_BUNSHIN_ROLE_ASSIGNMENT_TOKEN"
BUNSHIN_RUNTIME_DB_PATH_ENV = "PAL_BUNSHIN_RUNTIME_DB_PATH"
NATIVE_ROLE_MODEL_SERVICE = "native_role_v1"
WORKFLOW_QUERY_PROTOCOL = "pal.bunshin.queries.v1"
# What the Manager puts in a native role's environment for its model: the entry's
# token, and the socket file the entry listens on for that role (the resident
# reads the second, model/host_lane.hpp).
ROLE_MODEL_TOKEN_ENV = "PAL_ROLE_MODEL_TOKEN"
MODEL_ENTRY_SOCKET_ENV = "PAL_NATIVE_MODEL_ENTRY_SOCKET"
MODEL_POLICY_ORIGIN_ENV = "PAL_NATIVE_MODEL_POLICY_ORIGIN"
# An older Manager silently treated every request as generation. A new method
# name makes a mixed worker/Manager generation fail before provider submission.
LLM_TRANSPORT_STREAM_METHOD = "llm_transport_stream_v2"
LLM_SEMANTIC_STREAM_METHOD = "llm_semantic_stream_v3"


def bunshin_runtime_dir(runtime_root: Path) -> Path:
    return Path(runtime_root) / "data" / "bunshin"


def bunshin_socket_path(runtime_root: Path) -> Path:
    return _bunshin_endpoint(runtime_root).socket_path


def bunshin_port_path(runtime_root: Path) -> Path:
    return _bunshin_endpoint(runtime_root).port_path


def bunshin_role_socket_path(runtime_root: Path) -> Path:
    return _bunshin_role_endpoint(runtime_root).socket_path


class BunshinManagerRpcError(SidecarRpcError):
    pass


DEFAULT_BUNSHIN_MANAGER_REQUEST_TIMEOUT_SECONDS = 300.0


@dataclass
class BunshinManagerClient:
    runtime_root: Path
    request_timeout_seconds: float = DEFAULT_BUNSHIN_MANAGER_REQUEST_TIMEOUT_SECONDS
    _client: SidecarRpcClient = field(init=False, repr=False)

    def __post_init__(self) -> None:
        self._client = SidecarRpcClient(
            endpoint=_bunshin_endpoint(self.runtime_root),
            request_timeout_seconds=self.request_timeout_seconds,
        )

    @property
    def socket_path(self) -> Path:
        return bunshin_socket_path(self.runtime_root)

    async def request(self, method: str, params: dict[str, Any] | None = None) -> dict[str, Any]:
        try:
            return await self._client.request(method, params)
        except SidecarRpcError as exc:
            raise BunshinManagerRpcError(str(exc), kind=exc.kind, payload=exc.payload) from exc

    async def stream(
        self,
        method: str,
        params: dict[str, Any] | None = None,
    ) -> AsyncIterator[dict[str, Any]]:
        try:
            async for item in self._client.stream(method, params):
                yield item
        except SidecarRpcError as exc:
            raise BunshinManagerRpcError(str(exc), kind=exc.kind, payload=exc.payload) from exc

    def request_sync(self, method: str, params: dict[str, Any] | None = None) -> dict[str, Any]:
        return run_blocking(self.request(method, params))

    def stream_sync(self, method: str, params: dict[str, Any] | None = None):
        return self._client.stream_sync(method, params)

    def health_sync(self) -> dict[str, Any]:
        return self.request_sync("health")

    def send_decision_sync(self, decision: dict[str, Any]) -> dict[str, Any]:
        return self.request_sync("send_decision", {"decision": dict(decision)})

    def send_clarification_sync(self, clarification: dict[str, Any]) -> dict[str, Any]:
        return self.request_sync("send_clarification", {"clarification": dict(clarification)})

    async def refresh_llm_endpoints(self) -> dict[str, Any]:
        return await self.request("refresh_llm_endpoints")

    def shutdown_sync(self, *, graceful: bool = True, timeout_seconds: float | None = None) -> dict[str, Any]:
        params: dict[str, Any] = {"graceful": graceful}
        if timeout_seconds is not None:
            params["timeout_seconds"] = timeout_seconds
        return self.request_sync("shutdown", params)


@dataclass
class BunshinRoleGatewayClient:
    runtime_root: Path
    access_token: str
    request_timeout_seconds: float = DEFAULT_BUNSHIN_MANAGER_REQUEST_TIMEOUT_SECONDS
    _client: SidecarRpcClient = field(init=False, repr=False)

    def __post_init__(self) -> None:
        if not str(self.access_token or "").strip():
            raise ValueError("role gateway access token is required")
        self._client = SidecarRpcClient(
            endpoint=_bunshin_role_endpoint(self.runtime_root),
            request_timeout_seconds=self.request_timeout_seconds,
            unix_only=os.environ.get("PAL_BUNSHIN_SANDBOXED") == "1",
        )

    @property
    def socket_path(self) -> Path:
        return bunshin_role_socket_path(self.runtime_root)

    async def request(self, method: str, params: dict[str, Any] | None = None) -> dict[str, Any]:
        payload = {**dict(params or {}), "access_token": str(self.access_token)}
        try:
            return await self._client.request(method, payload)
        except SidecarRpcError as exc:
            raise BunshinManagerRpcError(str(exc), kind=exc.kind, payload=exc.payload) from exc

    async def stream(
        self,
        method: str,
        params: dict[str, Any] | None = None,
    ) -> AsyncIterator[dict[str, Any]]:
        payload = {**dict(params or {}), "access_token": str(self.access_token)}
        try:
            async for item in self._client.stream(method, payload):
                yield item
        except SidecarRpcError as exc:
            raise BunshinManagerRpcError(str(exc), kind=exc.kind, payload=exc.payload) from exc

    def request_sync(self, method: str, params: dict[str, Any] | None = None) -> dict[str, Any]:
        return run_blocking(self.request(method, params))

    def stream_sync(self, method: str, params: dict[str, Any] | None = None):
        payload = {**dict(params or {}), "access_token": str(self.access_token)}
        return self._client.stream_sync(method, payload)


async def open_manager_connection(runtime_root: Path):
    return await open_sidecar_connection(_bunshin_endpoint(runtime_root))


async def start_manager_server(runtime_root: Path, handler):
    return await start_sidecar_server(_bunshin_endpoint(runtime_root), handler)


async def cleanup_manager_endpoint(runtime_root: Path) -> None:
    await cleanup_sidecar_endpoint(_bunshin_endpoint(runtime_root))


async def start_role_gateway_server(runtime_root: Path, handler):
    return await start_sidecar_server(_bunshin_role_endpoint(runtime_root), handler)


async def cleanup_role_gateway_endpoint(runtime_root: Path) -> None:
    await cleanup_sidecar_endpoint(_bunshin_role_endpoint(runtime_root))


def _bunshin_endpoint(runtime_root: Path) -> SidecarEndpoint:
    return SidecarEndpoint(runtime_root=Path(runtime_root), name="bunshin")


def _bunshin_role_endpoint(runtime_root: Path) -> SidecarEndpoint:
    return SidecarEndpoint(
        runtime_root=Path(runtime_root),
        name="bunshin-role",
        socket_filename="role.sock",
        port_filename="role.port",
    )
