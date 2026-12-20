"""The local HTTP entry a native role's model traffic goes through.

The role is the common resident: it speaks provider HTTP with its own shape
images and keeps its own cache path. In a no-network sandbox that HTTP reaches
no provider, so the Manager side holds the entry. The role's endpoint names it
as its base URL; it admits the role by a token minted here, and carries each
request, byte for byte, to the upstream the Manager chose, with the Manager's
own headers. It reads nothing of the wire: no shape, no event, no usage.

The entry listens on loopback, or on a socket file inside a role root that a
sandbox can bind, since an unshared network has no shared loopback.
"""
from __future__ import annotations

from collections import deque
from collections.abc import Mapping
from dataclasses import dataclass, field
import hmac
import http.client
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import re
import secrets
import socket
import stat
import threading
import time
from typing import Any, Callable, cast
from urllib.parse import SplitResult, parse_qsl, urlencode, urlsplit, urlunsplit

from pal.llm.endpoint_spec import LLMEndpointSpec
from pal.llm.ir import WireShape

# The host a role's endpoint names when the entry is a socket file. A URL
# still needs one; the socket decides where the request goes.
SOCKET_HOST = "pal-model-entry"
# The headers a shape's access uses for a credential.
CREDENTIAL_HEADERS = ("Authorization", "x-api-key", "x-goog-api-key")
# Headers that carry the role's own credential, or belong to the connection
# the request arrived on. None of them goes upstream.
DROPPED_HEADERS = frozenset({
    "host", "connection", "keep-alive", "proxy-authenticate", "proxy-authorization", "te", "trailer", "trailers",
    "transfer-encoding", "upgrade", "content-length", "expect", "authorization", "x-api-key", "x-goog-api-key",
})
# Headers that belong to the upstream connection alone.
HOP_BY_HOP_HEADERS = frozenset({
    "connection", "keep-alive", "proxy-authenticate", "proxy-authorization", "te", "trailer", "trailers", "transfer-encoding", "upgrade",
})
MAX_REQUEST_BYTES = 64 * 1024 * 1024
# Where each wire shape's access puts an API key, header and prefix: the native
# binding policy's own (model/assembly/builtin_binding_policy.hpp).
CREDENTIAL_CARRIERS: Mapping[WireShape, tuple[str, str]] = {
    WireShape.OPENAI_COMPLETION: ("Authorization", "Bearer "),
    WireShape.OPENAI_RESPONSE: ("Authorization", "Bearer "),
    WireShape.ANTHROPIC_MESSAGES: ("x-api-key", ""),
    WireShape.GEMINI_INTERACTIONS: ("x-goog-api-key", ""),
}


@dataclass(frozen=True)
class Upstream:
    """Where the Manager sends a role's model traffic, and with which headers.

    ``base_url`` is the provider's, with the path prefix its shapes append to.
    """

    base_url: str
    headers: Mapping[str, str] = field(default_factory=dict)
    timeout_seconds: float = 3900.0
    socket_path: Path | None = None


@dataclass
class Exchange:
    """What the entry did with one request. The wire itself is not kept."""

    method: str
    path: str
    peer: str
    status: int
    request_bytes: int
    response_bytes: int
    elapsed_seconds: float
    failure: str = ""


def _clear_socket_path(path: Path) -> None:
    try:
        observed = os.lstat(path)
    except FileNotFoundError:
        return
    if not stat.S_ISSOCK(observed.st_mode):
        raise FileExistsError(f"{path} exists and is not a socket")
    path.unlink()


class _Server(ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = True

    def __init__(self, front: ModelFront, address: tuple[str, int] | Path) -> None:
        self.front = front
        self.path: Path | None = None
        bound: Any = address
        if isinstance(address, Path):
            self.path = address
            self.address_family = socket.AF_UNIX
            _clear_socket_path(address)
            bound = str(address)
        super().__init__(bound, _Entry)
        if self.path is not None:
            os.chmod(self.path, 0o600)

    def server_bind(self) -> None:
        if self.path is None:
            super().server_bind()
            return
        self.socket.bind(str(self.path))
        self.server_name = SOCKET_HOST
        self.server_port = 0

    def server_close(self) -> None:
        super().server_close()
        if self.path is not None:
            _clear_socket_path(self.path)


class _Entry(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    server_version = "PalRoleModelEntry/1.0"
    sys_version = ""
    # An idle kept-alive connection is closed, never held for a role that is gone.
    timeout = 30

    @property
    def front(self) -> ModelFront:
        return cast(_Server, self.server).front

    def do_GET(self) -> None:
        self._relay()

    def do_POST(self) -> None:
        self._relay()

    def log_message(self, format: str, *args: Any) -> None:  # noqa: A002 - the stdlib's own signature
        return

    def _refuse(self, status: int, message: str) -> None:
        body = json.dumps({"error": {"message": message, "type": "role_model_entry"}}).encode("utf-8")
        self.close_connection = True
        self.send_response(status)
        self.send_header("Connection", "close")
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def _admitted(self, front: ModelFront, parts: SplitResult) -> bool:
        """The role's token, wherever a shape's access put it: a bearer, a key header, a query key."""
        token = front.token.encode("utf-8")

        def same(value: str) -> bool:
            offered = value.encode("utf-8")
            return hmac.compare_digest(offered, token) or hmac.compare_digest(offered, f"Bearer {front.token}".encode("utf-8"))

        if any(same(self.headers.get(name) or "") for name in CREDENTIAL_HEADERS):
            return True
        return any(same(value) for _key, value in parse_qsl(parts.query, keep_blank_values=True))

    def _peer(self) -> str:
        """Which connection the request came on, so kept-alive reuse can be seen."""
        address = self.client_address
        return ":".join(str(part) for part in address) if isinstance(address, tuple) else "socket"

    def _relay(self) -> None:
        front = self.front
        started = time.monotonic()
        try:
            parts = urlsplit(self.path)
        except ValueError:
            self._refuse(400, "invalid model request path")
            return
        peer = self._peer()

        def record(status: int, request_bytes: int, response_bytes: int, failure: str = "") -> Exchange:
            receipt = Exchange(self.command, parts.path[:256], peer, status, request_bytes, response_bytes, time.monotonic() - started, failure)
            front._exchanges.append(receipt)
            return receipt

        if front.closing:
            self._refuse(503, "the role's model entry is closing")
            return
        if not self._admitted(front, parts):
            record(401, 0, 0, "refused credential")
            self._refuse(401, "the role's model entry refused its credential")
            return
        if "Transfer-Encoding" in self.headers:
            record(411, 0, 0, "chunked request body")
            self._refuse(411, "the role's model entry takes a length with a body")
            return
        length_header = self.headers.get("Content-Length", "0")
        if (len(length_header) > 16 or not length_header.isascii() or not length_header.isdecimal()
                or len(self.headers.get_all("Content-Length", [])) > 1):
            record(400, 0, 0, "invalid request length")
            self._refuse(400, "invalid model request length")
            return
        length = int(length_header)
        if length > MAX_REQUEST_BYTES:
            record(413, 0, 0, "request too large")
            self._refuse(413, "the role's model entry refuses that large a body")
            return
        body = self.rfile.read(length) if length > 0 else None
        if len(body or b"") != length or (front.allow and not front.allow(self.command, parts, body)):
            record(403, 0, 0, "outside model grant")
            self._refuse(403, "request outside the model grant")
            return
        headers = {
            name: value for name, value in self.headers.items()
            if name.lower() not in DROPPED_HEADERS and front.token not in value
            and (front.allow is None or name.lower() in ALLOWED_MODEL_HEADERS)
        }
        headers.update(front.upstream.headers)
        connection = front._connection()
        try:
            connection.request(self.command, front._target(parts), body=body, headers=headers)
            response = connection.getresponse()
        except (OSError, http.client.HTTPException) as exc:
            connection.close()
            record(0, length, 0, f"{type(exc).__name__}: {exc}")
            self._refuse(502, f"the role's model entry could not reach its upstream: {type(exc).__name__}")
            return
        received = 0
        failure = ""
        recorded: Exchange | None = None
        try:
            self.send_response(response.status)
            for name, value in response.getheaders():
                if name.lower() not in HOP_BY_HOP_HEADERS and name.lower() != "content-length":
                    self.send_header(name, value)
            self.send_header("Transfer-Encoding", "chunked")
            self.end_headers()
            while True:
                chunk = response.read1(64 * 1024)
                if not chunk:
                    break
                received += len(chunk)
                self.wfile.write(b"%x\r\n" % len(chunk) + chunk + b"\r\n")
                self.wfile.flush()
            # The record exists before the role can have seen the end of its response.
            recorded = record(response.status, length, received)
            self.wfile.write(b"0\r\n\r\n")
            self.wfile.flush()
        except (BrokenPipeError, ConnectionResetError):
            failure = "the role closed its side"
        except (OSError, http.client.HTTPException) as exc:
            # The status line is gone; the role sees its body cut short.
            failure = f"the upstream broke off: {type(exc).__name__}"
            self.close_connection = True
        finally:
            response.close()
            connection.close()
            if recorded:
                recorded.failure = failure
            else:
                record(response.status, length, received, failure)


ALLOWED_MODEL_HEADERS = frozenset({
    "content-type", "accept", "accept-encoding", "user-agent", "anthropic-version", "anthropic-beta",
    "openai-beta", "x-goog-api-client", "api-revision", "idempotency-key",
})


_PATHS = {
    "openai_completion": {"/chat/completions"},
    "openai_response": {"/responses", "/responses/input_tokens", "/responses/compact"},
    "anthropic_messages": {"/messages", "/messages/count_tokens"},
    "gemini_interactions": {"/interactions"},
}


def _object(pairs):
    value = dict(pairs)
    if len(value) != len(pairs):
        raise ValueError("Duplicate request field")
    return value


def model_admission(endpoint: LLMEndpointSpec) -> Callable[[str, SplitResult, bytes | None], bool]:
    paths = _PATHS[endpoint.wire_shape]
    # Gemini count carries the bound model in both the URI and a nested
    # generateContentRequest. Never treat an arbitrary models/* path as a grant.
    count_model = None
    if endpoint.wire_shape == "gemini_interactions" and re.fullmatch(r"[A-Za-z0-9.-]+", endpoint.model_id):
        count_model = f"models/{endpoint.model_id}"

    def check(method: str, url: SplitResult, body: bytes | None) -> bool:
        if method != "POST" or not body or url.scheme or url.netloc or url.fragment:
            return False
        if url.query not in ("", "alt=sse", "beta=true"):
            return False
        counting = count_model is not None and not url.query and url.path == f"/{count_model}:countTokens"
        if not counting and not any(url.path == prefix + path for prefix in ("", "/v1", "/v1beta") for path in paths):
            return False
        try:
            data = json.loads(body, object_pairs_hook=_object)
            if counting:
                if type(data) is not dict or set(data) != {"generateContentRequest"}:
                    return False
                nested = data["generateContentRequest"]
                return type(nested) is dict and nested.get("model") == count_model
            return type(data) is dict and data.get("model") == endpoint.model_id
        except (ValueError, RecursionError):
            return False

    return check


class _LocalConnection(http.client.HTTPConnection):
    def __init__(self, path: Path, timeout: float) -> None:
        super().__init__(SOCKET_HOST, timeout=timeout)
        self.path = path

    def connect(self) -> None:
        connection = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        try:
            connection.settimeout(self.timeout)
            connection.connect(str(self.path))
        except BaseException:
            connection.close()
            raise
        self.sock = connection


class ModelFront:
    """One role's model entry: its token, its listener, and what it relayed."""

    def __init__(
        self, upstream: Upstream, *, token: str | None = None, host: str = "127.0.0.1", port: int = 0, socket_path: Path | None = None,
        allow: Callable[[str, SplitResult, bytes | None], bool] | None = None,
    ) -> None:
        parts = urlsplit(upstream.base_url)
        if parts.scheme not in {"http", "https"} or not parts.netloc or parts.query or parts.fragment or "@" in parts.netloc:
            raise ValueError("an upstream base_url is an http(s) origin with an optional path prefix")
        self._upstream = upstream
        self.allow = allow
        self._token = token if token is not None else secrets.token_urlsafe(32)
        self._prefix = parts.path.rstrip("/")
        self.closing = False
        self._exchanges: deque[Exchange] = deque(maxlen=128)
        self._serving = False
        self._server = _Server(self, socket_path if socket_path is not None else (host, port))

    @property
    def exchanges(self) -> list[Exchange]:
        """Return a bounded diagnostic snapshot, including concurrent connections."""
        return list(self._exchanges)

    @property
    def token(self) -> str:
        """The role's credential, which the entry swaps for the upstream's own."""
        return self._token

    @property
    def upstream(self) -> Upstream:
        return self._upstream

    @property
    def socket_path(self) -> Path | None:
        return self._server.path

    @property
    def url(self) -> str:
        """What the role's endpoint names as its base_url: this entry's origin, no path."""
        path = self._server.path
        if path is not None:
            return f"http://{SOCKET_HOST}"
        host, port = cast(tuple[str, int], self._server.server_address[:2])
        return f"http://{host}:{port}"

    def start(self) -> None:
        self._serving = True
        threading.Thread(target=self._server.serve_forever, args=(0.10,), name="role-model-entry", daemon=True).start()

    def close(self) -> None:
        """Stop listening and refuse what arrives after. A relay in flight ends when either side closes."""
        self.closing = True
        if self._serving:
            self._server.shutdown()
        self._server.server_close()

    def _target(self, parts: SplitResult) -> str:
        """The upstream's path: its prefix, the role's path, and the role's query without its token."""
        if not any(value == self._token for _key, value in parse_qsl(parts.query, keep_blank_values=True)):
            return urlunsplit(("", "", self._prefix + parts.path, parts.query, ""))
        kept = [(key, value) for key, value in parse_qsl(parts.query, keep_blank_values=True) if value != self._token]
        return urlunsplit(("", "", self._prefix + parts.path, urlencode(kept), ""))

    def _connection(self) -> http.client.HTTPConnection:
        parts = urlsplit(self._upstream.base_url)
        timeout = self._upstream.timeout_seconds
        if self._upstream.socket_path:
            return _LocalConnection(self._upstream.socket_path, timeout)
        if parts.scheme == "https":
            return http.client.HTTPSConnection(parts.netloc, timeout=timeout)
        return http.client.HTTPConnection(parts.netloc, timeout=timeout)


def upstream_for(endpoint: LLMEndpointSpec, api_key: str | None, *, timeout_seconds: float = 3900.0) -> Upstream:
    """The upstream for one of the Manager's endpoints: where it is, and its key where its shape's access puts it.

    The key is resolved by the Manager side. An endpoint that speaks websocket,
    or whose access is OAuth, has no relay here; neither has an API-key
    endpoint without its key. A local provider's endpoint goes up with no
    credential at all.
    """
    if endpoint.transport != "http":
        raise ValueError(f"the entry relays http, not {endpoint.transport!r}")
    if endpoint.auth_kind == "oauth":
        raise ValueError("the entry does not relay OAuth access")
    key = api_key if endpoint.auth_kind == "api_key_ref" else None
    if endpoint.auth_kind == "api_key_ref" and not key:
        raise ValueError(f"no credential for endpoint {endpoint.endpoint_id!r}")
    header, prefix = CREDENTIAL_CARRIERS[WireShape(endpoint.wire_shape)]
    return Upstream(endpoint.base_url, {header: prefix + key} if key else {}, timeout_seconds)
